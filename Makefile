CC      = qcc
TARGET  = -Vgcc_ntox86_64
CFLAGS  = -Wall -Wextra -O2

all: cutover.ifs

brake_ecu: src/brake_ecu.c src/cutover_proto.h
	$(CC) $(TARGET) $(CFLAGS) -o $@ src/brake_ecu.c -lslog2

cutover_supervisor: src/cutover_supervisor.c src/cutover_proto.h
	$(CC) $(TARGET) $(CFLAGS) -o $@ src/cutover_supervisor.c -lslog2

cutover_test: src/cutover_test.c src/cutover_proto.h
	$(CC) $(TARGET) $(CFLAGS) -o $@ src/cutover_test.c

cutover.ifs: brake_ecu cutover_supervisor cutover_test cutover.build
	mkifs cutover.build cutover.ifs

clean:
	rm -f brake_ecu cutover_supervisor cutover_test cutover.ifs
