#!/usr/bin/env bash
# Hydra engine lane: compilers, GMP, and FLINT 3 built from the tarball copied to ~/flint.tar.gz.
set -x
sudo apt-get update -q && sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q build-essential unzip bc m4 libgmp-dev libmpfr-dev rsync tmux zstd python3 time fio xfsprogs nvme-cli
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled
(cd /tmp && curl -sL "https://awscli.amazonaws.com/awscli-exe-linux-$(uname -m).zip" -o awscli.zip && unzip -q -o awscli.zip && sudo ./aws/install --update >/dev/null) || true
for _ in $(seq 60); do [ -s ~/flint.tar.gz ] && break; sleep 5; done
mkdir -p ~/deps/src && cd ~/deps/src && tar xzf ~/flint.tar.gz && cd flint-3.4.0 && \
  ./configure --prefix=$HOME/deps/flint --disable-static CFLAGS="-O3 -march=native" > ../conf.log 2>&1 && \
  make -j"$(nproc)" > ../make.log 2>&1 && make install > ../inst.log 2>&1 && touch ~/.bootstrap-done
