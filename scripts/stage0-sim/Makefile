CC ?= gcc
CFLAGS := -Wall -Wextra -Werror -std=c99 -O2 -pedantic
FREESTANDING_FLAGS := -Wall -Wextra -Werror -std=c99 -O2 -ffreestanding -fno-builtin

TARGET := test_stage0_picker
SRCS := stage0_picker.c test_stage0_picker.c
FREESTANDING_OBJ := stage0_picker.freestanding.o

.PHONY: all test freestanding-check clean

all: $(TARGET)

$(TARGET): $(SRCS) stage0_picker.h
	$(CC) $(CFLAGS) $(SRCS) -o $(TARGET)

freestanding-check: stage0_picker.c stage0_picker.h
	$(CC) $(FREESTANDING_FLAGS) -c stage0_picker.c -o $(FREESTANDING_OBJ)

test: freestanding-check $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) $(FREESTANDING_OBJ)
