/**
 * imgmovie.c
 *
 * Takes a JPEG image and generates n copies of it, each with a randomly
 * selected filter (grayscale, redscale, greenscale, bluescale, inverted).
 * The output frames (frame0.jpg, frame1.jpg, ...) can be stitched into a
 * movie with ffmpeg, just like mandelmovie.
 *
 * Parallelism:
 *   - Processes: up to P child processes run at once, each making one frame.
 *   - Threads:   each child splits its frame into T horizontal bands and
 *                filters them in parallel with pthreads.
 *
 * Build:  make            (or: gcc -Wall -O2 -o imgmovie imgmovie.c -ljpeg -lpthread)
 * Usage:  ./imgmovie -i input.jpg [-n frames] [-p procs] [-t threads]
 *                    [-o prefix] [-s seed] [-f filter]
 *                    [-m movie.mp4] [-r fps] [-x]
 * Filter: gray, red, green, blue, invert, or random (default: random per frame)
 * Movie:   after the frames are written, ffmpeg is run automatically to
 *          build the movie (default movie.mp4). Use -x to skip it.
 */

#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <jpeglib.h>

/* ---------- Types ---------- */

typedef enum {
    GRAYSCALE,
    REDSCALE,
    GREENSCALE,
    BLUESCALE,
    MAGNETASCALE,
    YELLOWSCALE,
    CYANSCALE,
    INVERTED,
    NUM_FILTERS
} filter_t;

static const char *filter_names[NUM_FILTERS] = {
    "grayscale", "redscale", "greenscale", "bluescale", "magentascale", "yellowscale", "cyanscale", "inverted"
};


typedef struct {
    unsigned char *data;   /* interleaved RGB, 3 bytes per pixel */
    int width;
    int height;
} image_t;

typedef struct {
    const image_t *src;
    image_t *dst;
    filter_t filter;
    int row_start;         /* inclusive */
    int row_end;           /* exclusive */
} thread_args_t;

/* ---------- JPEG I/O (libjpeg) ---------- */

static int read_jpeg(const char *filename, image_t *img)
{
    FILE *fp = fopen(filename, "rb");
    if (!fp) {
        perror(filename);
        return -1;
    }

    struct jpeg_decompress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);
    jpeg_read_header(&cinfo, TRUE);
    cinfo.out_color_space = JCS_RGB;      /* force 3 channels, even for gray input */
    jpeg_start_decompress(&cinfo);

    img->width = cinfo.output_width;
    img->height = cinfo.output_height;
    size_t row_stride = (size_t)img->width * 3;
    img->data = malloc(row_stride * img->height);
    if (!img->data) {
        fprintf(stderr, "Out of memory reading %s\n", filename);
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return -1;
    }

    while (cinfo.output_scanline < cinfo.output_height) {
        unsigned char *row = img->data + cinfo.output_scanline * row_stride;
        jpeg_read_scanlines(&cinfo, &row, 1);
    }

    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    fclose(fp);
    return 0;
}

static int write_jpeg(const char *filename, const image_t *img, int quality)
{
    FILE *fp = fopen(filename, "wb");
    if (!fp) {
        perror(filename);
        return -1;
    }

    struct jpeg_compress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);
    jpeg_stdio_dest(&cinfo, fp);

    cinfo.image_width = img->width;
    cinfo.image_height = img->height;
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, quality, TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    size_t row_stride = (size_t)img->width * 3;
    while (cinfo.next_scanline < cinfo.image_height) {
        unsigned char *row = img->data + cinfo.next_scanline * row_stride;
        jpeg_write_scanlines(&cinfo, &row, 1);
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    fclose(fp);
    return 0;
}

/* ---------- Filtering (thread worker) ---------- */

static void *filter_band(void *arg)
{
    thread_args_t *a = (thread_args_t *)arg;
    int w = a->src->width;

    for (int y = a->row_start; y < a->row_end; y++) {
        for (int x = 0; x < w; x++) {
            size_t i = ((size_t)y * w + x) * 3;
            unsigned char r = a->src->data[i];
            unsigned char g = a->src->data[i + 1];
            unsigned char b = a->src->data[i + 2];

            /* Integer luminance: ~0.299R + 0.587G + 0.114B */
            unsigned char lum = (unsigned char)((77 * r + 150 * g + 29 * b) >> 8);

            unsigned char nr, ng, nb;
            switch (a->filter) {
            case GRAYSCALE:  nr = lum;     ng = lum;     nb = lum;     break;
            case REDSCALE:   nr = lum;     ng = 0;       nb = 0;       break;
            case GREENSCALE: nr = 0;       ng = lum;     nb = 0;       break;
            case BLUESCALE:  nr = 0;       ng = 0;       nb = lum;     break;
            case MAGNETASCALE: nr = lum;     ng = 0;       nb = lum;     break;
            case YELLOWSCALE:  nr = lum;     ng = lum;     nb = 0;       break;
            case CYANSCALE:    nr = 0;       ng = lum;     nb = lum;     break;
            case INVERTED:   nr = 255 - r; ng = 255 - g; nb = 255 - b; break;
            default:         nr = r;       ng = g;       nb = b;       break;
            }

            a->dst->data[i] = nr;
            a->dst->data[i + 1] = ng;
            a->dst->data[i + 2] = nb;
        }
    }
    return NULL;
}

/* ---------- One frame (runs inside a child process) ---------- */

static int make_frame(int frame, filter_t filter, const image_t *src,
                      int nthreads, const char *prefix)
{
    image_t dst = { NULL, src->width, src->height };
    dst.data = malloc((size_t)src->width * src->height * 3);
    if (!dst.data) {
        fprintf(stderr, "frame %d: out of memory\n", frame);
        return -1;
    }

    if (nthreads > src->height)
        nthreads = src->height;

    pthread_t tids[nthreads];
    thread_args_t args[nthreads];
    int rows_per = src->height / nthreads;
    int extra = src->height % nthreads;   /* spread leftover rows */
    int row = 0;

    for (int t = 0; t < nthreads; t++) {
        int count = rows_per + (t < extra ? 1 : 0);
        args[t] = (thread_args_t){ src, &dst, filter, row, row + count };
        row += count;
        if (pthread_create(&tids[t], NULL, filter_band, &args[t]) != 0) {
            perror("pthread_create");
            /* fall back: do this band on the current thread */
            filter_band(&args[t]);
            tids[t] = 0;
        }
    }
    for (int t = 0; t < nthreads; t++) {
        if (tids[t])
            pthread_join(tids[t], NULL);
    }

    char filename[256];
    snprintf(filename, sizeof filename, "%s%d.jpg", prefix, frame);
    int rc = write_jpeg(filename, &dst, 90);
    if (rc == 0)
        printf("[pid %d] wrote %s (%s)\n", getpid(), filename, filter_names[filter]);

    free(dst.data);
    return rc;
}

/* ---------- Movie (ffmpeg) ---------- */

/* Runs ffmpeg in a child process to turn prefix0.jpg, prefix1.jpg, ... into
   a movie. Returns 0 on success. */
static int make_movie(const char *prefix, int fps, const char *movie_name)
{
    char pattern[300], rate[16];
    snprintf(pattern, sizeof pattern, "%s%%d.jpg", prefix);
    snprintf(rate, sizeof rate, "%d", fps);

    char *args[] = {
        "ffmpeg", "-y", "-loglevel", "error",
        "-framerate", rate,
        "-i", pattern,
        /* yuv420p needs even dimensions, so pad odd sizes by 1 pixel */
        "-vf", "pad=ceil(iw/2)*2:ceil(ih/2)*2",
        "-pix_fmt", "yuv420p",
        (char *)movie_name,
        NULL
    };

    printf("Creating movie %s ...\n", movie_name);
    fflush(stdout);

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return -1;
    }
    if (pid == 0) {
        execvp("ffmpeg", args);
        perror("exec ffmpeg (is ffmpeg installed?)");
        _exit(127);
    }

    int status;
    if (waitpid(pid, &status, 0) < 0) {
        perror("waitpid");
        return -1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "ffmpeg failed\n");
        return -1;
    }
    printf("Movie written to %s\n", movie_name);
    return 0;
}

/* ---------- Main ---------- */

#define FILTER_RANDOM (-1)
#define FILTER_INVALID (-2)

/* Converts a name from -f into a filter_t, FILTER_RANDOM, or FILTER_INVALID. */
/* Converts a name from -f into a filter_t, FILTER_RANDOM, or FILTER_INVALID. */
static int parse_filter(const char *name)
{
    static const struct { const char *name; int filter; } table[] = {
        { "random",     FILTER_RANDOM },
        { "gray",       GRAYSCALE },  { "grayscale",  GRAYSCALE },
        { "grey",       GRAYSCALE },  { "greyscale",  GRAYSCALE },
        { "red",        REDSCALE },   { "redscale",   REDSCALE },
        { "green",      GREENSCALE }, { "greenscale", GREENSCALE },
        { "blue",       BLUESCALE },  { "bluescale",  BLUESCALE },
        { "magenta",    MAGNETASCALE },  { "magentascale",  MAGNETASCALE },
        { "yellow",     YELLOWSCALE },   { "yellowscale",   YELLOWSCALE },
        { "cyan",       CYANSCALE },     { "cyanscale",     CYANSCALE },
        { "invert",     INVERTED },   { "inverted",   INVERTED },
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (strcasecmp(name, table[i].name) == 0)
            return table[i].filter;
    }
    return FILTER_INVALID;
}

static void usage(const char *prog)
{
    fprintf(stderr,
        "Usage: %s -i input.jpg [-n frames] [-p procs] [-t threads] [-o prefix] [-s seed] [-f filter]\n"
        "          [-m movie.mp4] [-r fps] [-x]\n"
        "  -i  input JPEG image (required)\n"
        "  -n  number of frames to generate (default 50)\n"
        "  -p  max child processes at once  (default 4)\n"
        "  -t  threads per frame            (default 4)\n"
        "  -o  output filename prefix       (default \"frame\")\n"
        "  -s  random seed                  (default: time-based)\n"
        "  -f  filter for every frame: gray, red, green, blue, magenta, yellow, cyan, invert,\n"
        "      or random (default: random, a different pick per frame)\n"
        "  -m  movie filename               (default movie.mp4)\n"
        "  -r  movie frame rate in fps      (default 5)\n"
        "  -x  skip creating the movie, only write frames\n", prog);
}

int main(int argc, char *argv[])
{
    const char *input = NULL;
    const char *prefix = "frame";
    int nframes = 50, nprocs = 4, nthreads = 4;
    unsigned int seed = (unsigned int)time(NULL);
    int chosen_filter = FILTER_RANDOM;
    const char *movie_name = "movie.mp4";
    int fps = 5;
    int want_movie = 1;
    int opt;

    while ((opt = getopt(argc, argv, "i:n:p:t:o:s:f:m:r:xh")) != -1) {
        switch (opt) {
        case 'i': input = optarg; break;
        case 'n': nframes = atoi(optarg); break;
        case 'p': nprocs = atoi(optarg); break;
        case 't': nthreads = atoi(optarg); break;
        case 'o': prefix = optarg; break;
        case 's': seed = (unsigned int)strtoul(optarg, NULL, 10); break;
        case 'm': movie_name = optarg; break;
        case 'r': fps = atoi(optarg); break;
        case 'x': want_movie = 0; break;
        case 'f':
            chosen_filter = parse_filter(optarg);
            if (chosen_filter == FILTER_INVALID) {
                fprintf(stderr, "Unknown filter \"%s\"\n", optarg);
                usage(argv[0]);
                return EXIT_FAILURE;
            }
            break;
        default:  usage(argv[0]); return EXIT_FAILURE;
        }
    }

    if (!input || nframes < 1 || nprocs < 1 || nthreads < 1 || fps < 1) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    /* Read the image once in the parent; children inherit it via fork
       (copy-on-write), so it is never re-read from disk. */
    image_t src;
    if (read_jpeg(input, &src) != 0)
        return EXIT_FAILURE;
    printf("Loaded %s (%dx%d). Generating %d frames with %d processes x %d threads, filter: %s, seed %u\n",
           input, src.width, src.height, nframes, nprocs, nthreads,
           chosen_filter == FILTER_RANDOM ? "random" : filter_names[chosen_filter],
           seed);

    /* Pick every frame's filter in the parent BEFORE forking. If each child
       called rand() itself, they'd all inherit the same RNG state and pick
       the same filter. */
    filter_t *filters = malloc(sizeof(filter_t) * nframes);
    if (!filters) {
        free(src.data);
        return EXIT_FAILURE;
    }
    srand(seed);
    for (int i = 0; i < nframes; i++) {
        if (chosen_filter == FILTER_RANDOM)
            filters[i] = (filter_t)(rand() % NUM_FILTERS);
        else
            filters[i] = (filter_t)chosen_filter;
    }

    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);

    int active = 0, failures = 0, status;
    for (int i = 0; i < nframes; i++) {
        /* Limit concurrency: wait for a child to finish if we're at max. */
        if (active >= nprocs) {
            if (wait(&status) > 0) {
                active--;
                if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
                    failures++;
            }
        }

        fflush(stdout);   /* don't duplicate buffered output into the child */
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            failures += nframes - i;
            break;
        }
        if (pid == 0) {
            int rc = make_frame(i, filters[i], &src, nthreads, prefix);
            free(filters);
            free(src.data);
            fflush(stdout);
            exit(rc == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
        }
        active++;
    }

    /* Reap the remaining children. */
    while (active > 0) {
        if (wait(&status) > 0) {
            active--;
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
                failures++;
        } else {
            break;
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &end);
    double elapsed = (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;
    printf("Done: %d frames, %d failed, %.3f seconds\n", nframes, failures, elapsed);

    free(filters);
    free(src.data);

    if (failures) {
        fprintf(stderr, "Some frames failed, skipping movie creation\n");
        return EXIT_FAILURE;
    }
    if (want_movie && make_movie(prefix, fps, movie_name) != 0)
        return EXIT_FAILURE;
    return EXIT_SUCCESS;
}