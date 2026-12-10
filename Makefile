# Makefile for imgmovie
CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -c
LDFLAGS = -ljpeg -lpthread
SOURCES = imgmovie.c
OBJECTS = $(SOURCES:.c=.o)
EXE     = imgmovie

# Defaults for "make run" (override: make run IMG=pic.jpg N=100 P=8 T=8 F=blue)
IMG ?= input.jpg
N   ?= 50
P   ?= 4
T   ?= 4
F   ?= random

all: $(EXE)

$(EXE): $(OBJECTS)
	$(CC) -o $@ $(OBJECTS) $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -o $@ $<

run: $(EXE)
	./$(EXE) -i $(IMG) -n $(N) -p $(P) -t $(T) -f $(F)

clean:
	rm -f $(EXE) $(OBJECTS) frame*.jpg movie.mp4
