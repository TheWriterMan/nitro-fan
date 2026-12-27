PREFIX ?= /usr/local
CFLAGS ?= -O2
WARN = -Wall -Wextra
SBIN = $(DESTDIR)$(PREFIX)/sbin
UNITS = $(DESTDIR)/etc/systemd/system
DRACUT = $(DESTDIR)/usr/lib/dracut/modules.d/99nitro-fan
SHARE = $(DESTDIR)$(PREFIX)/share
# The early boot image keeps its own copy of the program and the settings.
REBUILD = if command -v update-initramfs >/dev/null; then update-initramfs -u; else dracut --force; fi

nitro-fan: src/nitro-fan.c
	$(CC) $(CFLAGS) $(WARN) $(LDFLAGS) -o $@ $<

test: nitro-fan
	$(CC) -g -fsanitize=address,undefined $(WARN) -pthread -o test-run tests/test.c
	ASAN_OPTIONS=detect_leaks=0 ./test-run
	python3 tests/test_gui.py
	sh tests/test_early.sh

# The program is replaced by a rename, because a running one can't be written to. Your settings are never overwritten.
install: nitro-fan
	install -D -m 0755 nitro-fan $(SBIN)/nitro-fan.new
	mv $(SBIN)/nitro-fan.new $(SBIN)/nitro-fan
	test -e $(DESTDIR)/etc/nitro-fan.conf || install -D -m 0644 data/nitro-fan.conf $(DESTDIR)/etc/nitro-fan.conf
	install -d $(UNITS)
	sed 's|@PREFIX@|$(PREFIX)|g' data/nitro-fan.service > $(UNITS)/nitro-fan.service
	test -n "$(DESTDIR)" || systemctl daemon-reload

# Optional: sets the fans a few seconds after the power button instead of when the system is up (dracut only).
install-early: install
	@test -n "$(DESTDIR)" || command -v dracut >/dev/null || { echo "install-early works with dracut only, and this system doesn't use it"; exit 1; }
	sed 's|@PREFIX@|$(PREFIX)|g' data/dracut/module-setup.sh | install -D -m 0755 /dev/stdin $(DRACUT)/module-setup.sh
	install -m 0755 data/dracut/nitro-fan-early.sh $(DRACUT)/nitro-fan-early.sh
	test -n "$(DESTDIR)" || { $(REBUILD); }

# Optional: the window (needs GTK 4 and libadwaita for Python).
install-gui: install
	sed 's|@PREFIX@|$(PREFIX)|g' gui/nitro-fan-gui | install -D -m 0755 /dev/stdin $(DESTDIR)$(PREFIX)/bin/nitro-fan-gui
	install -D -m 0644 gui/io.github.nitrofan.desktop $(SHARE)/applications/io.github.nitrofan.desktop
	sed 's|@PREFIX@|$(PREFIX)|g' gui/io.github.nitrofan.policy | install -D -m 0644 /dev/stdin $(DESTDIR)/usr/share/polkit-1/actions/io.github.nitrofan.policy

uninstall:
	test -n "$(DESTDIR)" || systemctl disable --now nitro-fan.service || true
	test -n "$(DESTDIR)" || $(SBIN)/nitro-fan auto || echo "The fans may still have the last speed: switch the laptop off and on."
	rm -f $(SBIN)/nitro-fan $(UNITS)/nitro-fan.service $(DESTDIR)$(PREFIX)/bin/nitro-fan-gui \
	  $(SHARE)/applications/io.github.nitrofan.desktop $(DESTDIR)/usr/share/polkit-1/actions/io.github.nitrofan.policy
	test -n "$(DESTDIR)" || systemctl daemon-reload
	if [ -d $(DRACUT) ]; then rm -r $(DRACUT); test -n "$(DESTDIR)" || { $(REBUILD); }; fi
	@echo "/etc/nitro-fan.conf is still there, with the mode set to auto."

clean:
	rm -f nitro-fan test-run

.PHONY: test install install-early install-gui uninstall clean
