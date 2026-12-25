CC       := gcc
CFLAGS   := -Wall -Wextra -Werror -O2 -std=c11
TARGETS  := tiny_kvm_vmm tiny_kvm_vmm64

all: $(TARGETS)

tiny_kvm_vmm: vmm.c
	$(CC) $(CFLAGS) -o $@ $<

tiny_kvm_vmm64: vmm64.c
	$(CC) $(CFLAGS) -o $@ $<

run: tiny_kvm_vmm
	./tiny_kvm_vmm

run64: tiny_kvm_vmm64
	./tiny_kvm_vmm64

clean:
	rm -f $(TARGETS)

.PHONY: all run run64 clean
