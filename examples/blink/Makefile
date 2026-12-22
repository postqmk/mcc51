MCC51 ?= mcc51

blink.hex: blink.bc
	$(MCC51) link $^ -o $@

%.bc: %.c
	$(MCC51) -c $< -o $@

clean:
	rm -f *.bc *.hex *.asm *.rel *.lst *.sym *.rst *.map *.mem *.lk *.ldlog *.ihx *.json

.PHONY: clean
