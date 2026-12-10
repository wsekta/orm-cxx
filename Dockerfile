# syntax=docker/dockerfile:1

FROM gcc:15-trixie AS gcc-dev

COPY scripts/install_mysql_client_debian.sh /tmp/install_mysql_client_debian.sh
RUN sh /tmp/install_mysql_client_debian.sh
COPY scripts/install_sqlserver_driver.sh /tmp/install_sqlserver_driver.sh

RUN apt-get update \
    && apt-get install --yes --no-install-recommends \
        ca-certificates curl libsqlite3-dev libpq-dev libtirpc-dev libncurses-dev unixodbc-dev postgresql-client \
        python3 python3-venv pkg-config bison flex perl sqlite3 \
    && bash /tmp/install_sqlserver_driver.sh \
    && python3 -m venv /opt/orm-cxx-tools \
    && /opt/orm-cxx-tools/bin/pip install --no-cache-dir cmake==3.31.6 ninja==1.13.0 \
    && ln -sf /usr/local/bin/gcc /usr/local/bin/gcc-15 \
    && ln -sf /usr/local/bin/g++ /usr/local/bin/g++-15 \
    && useradd --create-home --uid 1000 vscode \
    && git config --system --add safe.directory /workspaces/orm-cxx \
    && rm -rf /var/lib/apt/lists/*

ENV PATH="/opt/orm-cxx-tools/bin:${PATH}"
WORKDIR /workspaces/orm-cxx
USER vscode
CMD ["sleep", "infinity"]

FROM mcr.microsoft.com/devcontainers/base:ubuntu-24.04 AS dev

ARG DEBIAN_FRONTEND=noninteractive
COPY scripts/install_sqlserver_driver.sh /tmp/install_sqlserver_driver.sh

RUN apt-get update \
    && apt-get install --yes --no-install-recommends \
        ca-certificates \
        curl \
        bison \
        flex \
        clang-18 \
        clang-format-18 \
        clang-tidy-18 \
        clang-tools-18 \
        libclang-rt-18-dev \
        g++-14 \
        gcc-14 \
        git \
        lcov \
        libc++-18-dev \
        libc++abi-18-dev \
        libsqlite3-dev \
        unixodbc-dev \
        libpq-dev \
        libmysqlclient-dev \
        libtirpc-dev \
        libncurses-dev \
        llvm-18 \
        ninja-build \
        pkg-config \
        perl \
        python3 \
        python3-pip \
        python3-venv \
        postgresql-client \
        sqlite3 \
    && bash /tmp/install_sqlserver_driver.sh \
    && ln -sf /usr/bin/clang-18 /usr/local/bin/clang \
    && ln -sf /usr/bin/clang++-18 /usr/local/bin/clang++ \
    && ln -sf /usr/bin/clang-format-18 /usr/local/bin/clang-format \
    && ln -sf /usr/bin/clang-tidy-18 /usr/local/bin/clang-tidy \
    && ln -sf /usr/bin/llvm-cov-18 /usr/local/bin/llvm-cov \
    && ln -sf /usr/bin/llvm-profdata-18 /usr/local/bin/llvm-profdata \
    && rm -rf /var/lib/apt/lists/*

COPY tools/requirements-dev.txt /tmp/orm-cxx-requirements-dev.txt

RUN python3 -m venv /opt/orm-cxx-tools \
    && /opt/orm-cxx-tools/bin/pip install --no-cache-dir \
        --requirement /tmp/orm-cxx-requirements-dev.txt cmake==3.31.6 ninja==1.13.0 \
    && rm /tmp/orm-cxx-requirements-dev.txt \
    && git config --system --add safe.directory /workspaces/orm-cxx

ENV PATH="/opt/orm-cxx-tools/bin:${PATH}"
ENV CC=clang CXX=clang++

WORKDIR /workspaces/orm-cxx
USER vscode

CMD ["sleep", "infinity"]
