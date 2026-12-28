# Builds and tests. The toolchain is icpp-pro (requirements.txt).
#
# First time: make build-all   After a change in src/: make build build-test

SHELL := /bin/bash
TEST_IDENTITY ?= mail-sender-test
export PYTHONPATH := mock-aws

.PHONY: build-all build build-test test-python test-native test-wasm-exports test-canister \
	all-static check-static cpp-format cpp-format-check python-format python-format-check \
	python-lint python-type docker-build mock-aws smoke smoke-check

# The test build first: a build of everything empties build/
build-all:
	icpp build-wasm --to-compile all --config icpp-test.toml
	icpp build-wasm --to-compile mine-no-lib

build:
	icpp build-wasm --to-compile mine-no-lib

# Adds the dev_ methods; never deploy it
build-test:
	icpp build-wasm --to-compile mine-no-lib --config icpp-test.toml

# Needs no build
test-python:
	pytest test/test_build_config.py test/test_secret.py test/test_mock_aws.py

# Needs no replica: the test build on icpp's Mock IC, as a native executable
test-native:
	icpp build-native --config icpp-test.toml --to-compile all
	./build-native/mockic.exe

# Needs make build-all
test-wasm-exports:
	pytest test/test_wasm_exports.py

# Needs a local replica: icp network start -d
CANISTER_TESTS ?= test/canister
test-canister:
	pytest --network=local --identity=$(TEST_IDENTITY) --durations=10 $(CANISTER_TESTS)

# The mock of Amazon SES and SQS, DNS and websites, until Ctrl-C:
#   make mock-aws [MOCK_ARGS="--mail-server <canister id>"]
mock-aws:
	python -m mock_aws $(MOCK_ARGS)

# A mail server with its webmail, this canister and the mock, on a local network.
# WASMS is a folder with mail-sender-test.wasm, email-canister-test.wasm and
# webmail.wasm.
WASMS ?= build
smoke:
	python smoke/smoke.py --wasms $(WASMS) --identity $(TEST_IDENTITY)
smoke-check:
	python smoke/smoke.py --wasms $(WASMS) --identity $(TEST_IDENTITY) --check

# Static checks: make all-static formats and lints, make check-static changes nothing
ifndef CLANG_FORMAT
CLANG_FORMAT = $(shell python -c "from icpp import config_default as c; print(c.WASI_SDK_COMPILER_ROOT / 'bin/clang-format')")
endif
CPP_FILES := $(wildcard src/*.cpp src/*.h src/*.c native/*.cpp native/*.h)
PYTHON_DIRS := test smoke mock-aws
PYLINT_PATHS := $(wildcard test/*.py) test/canister smoke/smoke.py mock-aws/mock_aws

all-static: cpp-format python-format python-lint python-type
check-static: cpp-format-check python-format-check python-lint python-type

cpp-format:
	$(CLANG_FORMAT) --style=file -i $(CPP_FILES)
cpp-format-check:
	$(CLANG_FORMAT) --style=file --dry-run --Werror $(CPP_FILES)
python-format:
	python -m black $(PYTHON_DIRS)
python-format-check:
	python -m black --check $(PYTHON_DIRS)
python-lint:
	python -m pylint --rcfile=.pylintrc $(PYLINT_PATHS)
python-type:
	python -m mypy --config-file .mypy.ini --strict test smoke mock-aws/mock_aws

# The reproducible build, whose wasm is the one to install: out/
docker-build:
	mkdir -p out
	docker build --platform linux/amd64 -t mail-sender-build -f docker/Dockerfile .
	docker run --rm --platform linux/amd64 -v "$(CURDIR)/out:/out" mail-sender-build
