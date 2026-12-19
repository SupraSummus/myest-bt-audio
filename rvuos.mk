# rvuos's own Makefile, with the radio driver of this repository in place of rvuos's,
# run from rvuos's checkout by this repository's Makefile:
#   make -C $(RVUOS) -f <this file> RADIO_ESP=<this repository>/radio/esp32c6 ...
# rvuos gives the objects under its user/ its include paths by their place in the tree,
# so the driver's objects, which lie elsewhere, are given the same here.
include Makefile

$(BUILD)/$(RADIO_ESP)/%.o: CFLAGS += $(USER_INC)
