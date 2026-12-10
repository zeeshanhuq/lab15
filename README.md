# lab15

imgmovie  

A C program that takes a JPEG image, generates n filtered copies of it, and stitches them into a movie. It is similar in spirit to the mandelmovie lab: frames are produced in parallel, then combined with ffmpeg.  

Available filters:  
grayscale  
redscale  
greenscale  
bluescale  
magentascale  
yellowscale  
cyanscale  
color inverted  

By default each frame gets a randomly chosen filter. You can also pick one filter to apply to every frame.  

How it works  

Multiprocessing (fork). The parent process reads the image once, then forks child processes, one per frame. At most -p children run at the same time. When the limit is reached, the parent calls wait() until one finishes before forking the next. Children inherit the loaded image through copy-on-write, so it is never re-read from disk.  
Multithreading (pthreads). Each child splits its frame into -t horizontal bands of rows. Each band is filtered by its own thread, and the child joins all threads before writing the output JPEG.  
Random filter selection. All filters are chosen by the parent before forking. If each child called rand() itself, they would all inherit the same random state and pick the same filter.  
Movie creation. After all frames are written successfully, the program forks one more child that runs ffmpeg (via execvp) to build the movie.  

Requirements  

gcc and make  
libjpeg development files (Debian/Ubuntu: sudo apt install libjpeg-dev)  
ffmpeg (sudo apt install ffmpeg)  
Input must be a JPEG file  
Build  
make  

This compiles imgmovie.c and links with -ljpeg -lpthread.  

Usage  

./imgmovie -i input.jpg \[-n frames\] \[-p procs\] 
            \[-t threads\] \[-o prefix\] \[-s seed\]
            \[-f filter] \[-m movie.mp4\] \[-r fps\] \[-x\]

Option	Description	Default  
-i	Input JPEG image (required)	none  
-n	Number of frames to generate	50  
-p	Max child processes running at once	4  
-t	Threads per frame	4  
-o	Output frame filename prefix	frame  
-s	Random seed (same seed gives the same filter sequence)	time-based  
-f	Filter for every frame: gray, red, green, blue, magenta, yellow, cyan, invert, or random	random  
-m	Movie filename	movie.mp4  
-r	Movie frame rate (fps)	5  
-x	Skip movie creation, only write frames	off  
Filter names are case-insensitive, and the long forms (grayscale, inverted, etc.) also work.  

Examples  
Default run (50 frames, random filters, makes movie.mp4):  
./imgmovie -i photo.jpg  

100 frames, 8 processes, 2 threads each, reproducible filter order:  
./imgmovie -i photo.jpg -n 100 -p 8 -t 2 -s 42  

Every frame inverted, 24 fps, custom movie name:  
./imgmovie -i photo.jpg -f invert -r 24 -m inverted.mp4  

Frames only, no movie:  
./imgmovie -i photo.jpg -x  

Makefile targets  

Target	What it does  
make	Build imgmovie  
make run	Build and run with the defaults below  
make clean	Remove the executable, object files, frames, and movie  
make run accepts variables: IMG (default input.jpg), N (50), P (4), T (4), and F (random). For example:  
make run IMG=photo.jpg N=100 P=8 T=2 F=blue  

Output  

Frames: frame0.jpg, frame1.jpg, ... (&lt;prefix&gt;&lt;number.jpg&gt;)  
Movie: movie.mp4 (or the name given with -m)  
When the run finishes, the program prints the total elapsed time. Try different -p and -t values to compare how multiprocessing and multithreading affect speed. 

Notes and limitations  

Redscale, greenscale, and bluescale map the pixel's brightness into a single color channel. To keep only the original channel instead, change nr = lum (or ng/nb) to nr = r (or g/b) in filter_band().  
If any frame fails, the movie step is skipped.  
Images with odd pixel dimensions are padded by one pixel for the movie, since the yuv420p format requires even dimensions.  
With a single fixed filter (-f something other than random), every frame is identical, so the movie is a still image.  
