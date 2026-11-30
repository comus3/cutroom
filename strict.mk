# strict.mk: the build rules of this project. The compiler refuses sloppy code.
# Include it, then compile with $(STRICT_CFLAGS) and link with $(STRICT_LDFLAGS); tests add $(SAN_FLAGS).
# A warning is an error: fix the code, do not silence it (a suppression needs a comment saying why).
# -Wformat-truncation stays at 1: level 2 also fires where the code checks snprintf's result,
# which is the right way to handle a path that does not fit.
# GCC only (-fanalyzer). Generated code (wayland-scanner) is compiled with $(GENERATED_CFLAGS).
CC := gcc
STRICT_CFLAGS := -std=c17 -D_GNU_SOURCE -O2 -g \
    -Wall -Wextra -Wpedantic -Werror \
    -Wshadow -Wconversion -Wsign-conversion -Wdouble-promotion -Wformat=2 -Wformat-truncation=1 \
    -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition -Wredundant-decls \
    -Wvla -Wnull-dereference -Wcast-qual -Wcast-align -Wwrite-strings -Wundef \
    -Wswitch-enum -Wimplicit-fallthrough=5 -Wduplicated-cond -Wduplicated-branches -Wlogical-op \
    -fanalyzer \
    -D_FORTIFY_SOURCE=3 -fstack-protector-strong -fstack-clash-protection -fcf-protection \
    -fno-strict-aliasing -fPIE
STRICT_LDFLAGS := -pie -Wl,-z,relro,-z,now,-z,noexecstack
GENERATED_CFLAGS := -std=c17 -O2 -fPIE -w
# Tests: same warnings, plus the sanitizers (no fortify: it needs optimisation the sanitizers fight).
# -fno-analyzer: the analyzer already judged the real build, and it mistakes UBSan's own
# nonnull checks for the program's ("checked for NULL after dereferencing").
SAN_FLAGS := -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
    -U_FORTIFY_SOURCE -fno-analyzer
