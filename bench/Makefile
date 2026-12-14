CFLAGS += -std=c11 -Wall -Wextra
CPPFLAGS += -I../main $(shell pkg-config --cflags libcjson)
LDLIBS += $(shell pkg-config --libs libcjson)
rover: rover.c ../main/protocol.c ../main/protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) rover.c ../main/protocol.c $(LDLIBS) -o $@
check: protocol-test accessory-test fuel-test
	./protocol-test
	./accessory-test
	./fuel-test
protocol-test: ../tests/protocol.c ../main/protocol.c ../main/protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) ../tests/protocol.c ../main/protocol.c $(LDLIBS) -o $@
.PHONY: check

accessory-test: ../tests/accessory_config.c ../main/accessory_config.c ../main/chassis_config.c ../main/accessories.h ../main/chassis_config.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) $(LDLIBS) -o $@

fuel-test: ../tests/fuel_gauge.c ../main/fuel_gauge.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $< -o $@
