# rvuos's own Makefile, with the radio driver of this repository in place of rvuos's,
# run from rvuos's checkout by this repository's Makefile:
#   make -C $(RVUOS) -f <this file> RADIO_ESP=<this repository>/radio/esp32c6 ...
# rvuos gives the objects under its user/ its include paths by their place in the tree,
# so the driver's objects, which lie elsewhere, are given the same here.
include Makefile

$(BUILD)/$(RADIO_ESP)/%.o: CFLAGS += $(USER_INC)

# br_ll, the portable Basic Rate engine of radio/br_ll/, linked into every radio program, which the linker keeps of
# only what a program calls; its includes of the C library's string.h go to rvuos's lib/libc.h through its shim.
# The engine's radio on the C6 of radio/br_c6/, the link manager of radio/lmp/ and A2DP's sink of radio/a2dp/
# go the same way.
BR_LL     := $(RADIO_ESP)/../br_ll
BR_C6     := $(RADIO_ESP)/../br_c6
BR_LMP    := $(RADIO_ESP)/../lmp
BR_A2DP   := $(RADIO_ESP)/../a2dp
BR_LL_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(wildcard $(BR_LL)/*.c $(BR_C6)/*.c $(BR_LMP)/*.c $(BR_A2DP)/*.c))
$(BR_LL_OBJ): CFLAGS += $(USER_INC) -I$(BR_LL) -I$(BR_LL)/shim -I$(RADIO_ESP)
$(BUILD)/$(RADIO_ESP)/prog/%.o: CFLAGS += -I$(BR_LL) -I$(BR_LL)/shim -I$(BR_C6) -I$(BR_LMP) -I$(BR_A2DP)
RADIO_PROG_OBJ += $(BR_LL_OBJ)
$(foreach p,$(RADIO_PROGS),$(eval $(BUILD)/radio-$(p).elf: $(BR_LL_OBJ)))

# The programs too large for the smaller block of RAM take the station's, 128 KiB, see drv.h,
# which a program that needs no dump engine may: Basic Rate's, whose engine alone takes some 20 KiB.
RADIO_BIG_PROGS := speaker
define RADIO_BIG_RULE
$(BUILD)/radio-$(1).elf: $(BUILD)/$(RADIO_ESP)/prog/$(1).o $(RADIO_PROG_OBJ) $(LIB_OBJ) $(BUILD)/$(RADIO_ESP)/flash.ld
	$$(CC) $$(LDFLAGS) -Wl,-T,$(BUILD)/$(RADIO_ESP)/flash.ld $$(foreach s,$$(RADIO_ESP_ROM),-Wl,-T,$$(s)) \
		$$< $$(RADIO_PROG_OBJ) $$(LIB_OBJ) -o $$@
endef
$(foreach p,$(RADIO_BIG_PROGS),$(eval $(call RADIO_BIG_RULE,$(p))))
