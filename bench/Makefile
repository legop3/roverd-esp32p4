CFLAGS += -std=c11 -Wall -Wextra
CPPFLAGS += -I../main $(shell pkg-config --cflags libcjson)
LDLIBS += $(shell pkg-config --libs libcjson)
rover: rover.c ../main/protocol.c ../main/protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) rover.c ../main/protocol.c $(LDLIBS) -o $@
check: protocol-test
	./protocol-test
protocol-test: ../tests/protocol.c ../main/protocol.c ../main/protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) ../tests/protocol.c ../main/protocol.c $(LDLIBS) -o $@
.PHONY: check
