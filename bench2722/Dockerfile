FROM ubuntu:26.04
RUN apt-get update \
    && apt-get install -y --no-install-recommends binutils clang-19 g++-15 git python3 \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
ENTRYPOINT ["/bin/bash"]
