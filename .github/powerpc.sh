#!/usr/bin/env bash
set -euo pipefail
prefix="$HOME/store-powerpc"
mkdir -p "$prefix/bin"
for tool in ar as ld nm objcopy objdump ranlib readelf strip; do
  ln -sf "$TOOLCHAIN/bin/powerpc-eabi-$tool" "$prefix/bin/"
done
if [[ "$CACHE_HIT" != true ]]; then
  .github/apt.sh libgmp-dev libmpfr-dev libmpc-dev
  mkdir -p "$RUNNER_TEMP/gcc" "$RUNNER_TEMP/objects"
  export PATH="$prefix/bin:$PATH"
  tar -xf "$GCC_ARCHIVE" --strip-components=1 -C "$RUNNER_TEMP/gcc"
  cd "$RUNNER_TEMP/objects"
  ../gcc/configure --target=powerpc-eabi --prefix="$prefix" --enable-languages=c --enable-multilib \
    --without-headers --with-newlib --disable-nls --disable-shared --disable-bootstrap \
    --with-as="$prefix/bin/powerpc-eabi-as" --with-ld="$prefix/bin/powerpc-eabi-ld"
  make -j"$(nproc)" all-gcc all-target-libgcc
  make install-gcc install-target-libgcc
fi
echo "TOOLCHAIN=$prefix" >> "$GITHUB_ENV"
