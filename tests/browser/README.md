# NetSurf desktop check

Use a fresh x86_64 or AArch64 native desktop disk with the package manager,
a **test** public key and a signed local seed containing only `netsurf`.
Use an image without the Wayland bridge and without a preinstalled
browser. Follow [the package manual](../../docs/PACKAGES.md) for repository
creation. The browser opens the window service directly in the current session.

Build the server using the same SDK as the browser. Set `PORT` to the
retained `port-*` directory of that build, `SDK` to the application SDK,
and `WORK` to a fresh absolute scratch directory. The recipe's Mbed TLS
compiler wrapper supplies the same configuration as its static libraries.

```sh
export PATH="$SDK/bin:$PATH" OK_APP_DRIVER="$PORT/driver.json" TMPDIR="$WORK"
TLS="$PORT/source/mbedtls-3.6.8"
nice -n 10 "$PORT/mbedtls-cc" -I"$TLS/include" -Os -static -Wl,--gc-sections \
  tests/browser/site.c -L"$TLS/library" -lmbedtls -lmbedx509 -lmbedcrypto -o "$WORK/site"
nice -n 10 ok-strip "$WORK/site"
nice -n 10 python3 scripts/test_netsurf.py --arch "$ARCH" --qemu "$QEMU" --kernel "$KERNEL" \
  --rootfs "$IMAGE" --reference "$DESKTOP_HOST" --site "$WORK/site" --out "$WORK/shots"
```

The test uses the desktop workflow's account, terminal and QMP input.
It needs host OpenSSL, debugfs and e2fsck. Keep the output path short for
the QMP socket. The script adds a temporary two-day CA, a certificate with
only the DNS name `localhost`, its leaf key, a PNG and three JPEGs to a disposable disk
copy. Only the first desktop user can read the leaf key. The CA private key
stays on the host. The test runs the server on guest loopback ports 8080
and 8443. The browser receives the private CA via a command-line option.
The signed package and normal trust store stay unchanged.

The gate checks the RGB values of the PNG strip and every JPEG tile.
Review `http.png` for the blue and green PNG, two grey tile patterns with
opposite shading (baseline and progressive JPEG), a broken image for the
truncated JPEG, the coloured heading, Chinese glyphs and links.

The URL used for navigation must survive copy, clear and paste. Check
`preedit.png` for pinyin at the caret and the candidate window, `form.png`
for `Test 42你好`, `cut.png` for an empty field and `form-paste.png` for
its restored contents. The server must receive the UTF-8 query. Review
`page-copy.png` for selected Chinese text pasted into the address field,
`url-preedit.png` and `url-commit.png` for composition there. In `password.png`
expect five masked characters and no preedit while Chinese mode is active.
Use only dummy text for this check.

Check `https.png` for the secure heading and `wheel.png` for the end of the
page. The wrong-name URL must show a certificate refusal without a
proceed action. Check `resize.png` for a repaint inside the smaller frame.
The test also checks the server's HTTP request log, normal exit, cookie
file and cache directory. For a separate trust check, launch NetSurf from
the desktop menu while the server is still running. The default roots
should reject the private CA even on `https://localhost:8443/secure`.
