CC      := gcc
CFLAGS  := -Wall -Wextra -Werror -O2 -std=c11
TARGET  := tiny_kvm_vmm

all: $(TARGET)

$(TARGET): vmm.c
	$(CC) $(CFLAGS) -o $@ $<

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET)

.PHONY: all run clean
