# SPDX-License-Identifier: AGPL-3.0-or-later
APP = cameras
SRC = cameras.c fetch.c picture.c tjpgd/tjpgd.c
# speed over size: decoding pictures is the whole point
CFLAGS = -O2
LDLIBS = -pthread
# a full path, so the tests can point the cameras at pictures in tests/
O = $(CURDIR)/build
include $(T48_SDK)/share/t48/app.mk

# https:// on the phone, with the SDK's mbedTLS; the simulator's build has
# http:// and file:// only, so it needs nothing the PC may not have
$(O)/arm/$(APP)/$(APP): CFLAGS += -DCAM_TLS
$(O)/arm/$(APP)/$(APP): LDLIBS += -lmbedtls -lmbedx509 -lmbedcrypto

# with cameras: pictures from files and from a small web server, on the
# T48S's screen (tests/pictures) and on a T46S's (tests/small). Each folder's
# cameras.conf.in has @DIR@ for the folder itself.
check: check-pictures check-small
check-pictures check-small: $(O)/host/$(APP)/$(APP)
	@d=tests/$(patsubst check-%,%,$@); model='$(if $(filter check-small,$@),--model t46s)'; \
	for t in $$d/*.script; do echo "== $$t"; rm -rf $(O)/sim; mkdir -p $(O)/sim/apps; \
		sed "s#@DIR@#$(CURDIR)/tests/pictures#g" $$d/cameras.conf.in > $(O)/sim/apps/cameras.conf; \
		$(SIM) $$model --app $(APP) --script $$t || exit 1; done

.PHONY: check-pictures check-small

# how fast one camera can be, run by hand on the phone (see bench.c)
bench: $(O)/arm/cameras-bench
$(O)/arm/cameras-bench: bench.c fetch.c picture.c tjpgd/tjpgd.c $(wildcard *.h)
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(T48_FLAGS) -DCAM_TLS -static -s -o $@ bench.c fetch.c picture.c tjpgd/tjpgd.c -lmbedtls -lmbedx509 -lmbedcrypto
.PHONY: bench
