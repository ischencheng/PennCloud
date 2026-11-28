# PennCloud build: KVS coordinator/worker, frontend server/load balancer, SMTP server.
# Dependencies are found with pkg-config, so the same file works on Linux and
# macOS (Homebrew: grpc protobuf openssl boost curl pkg-config).
# Protobuf/gRPC sources are generated from KVS/proto/kvs.proto at build time.

CXX      ?= g++
PKGS     := grpc++ protobuf openssl
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++17 -Wall -pthread -MMD -MP -IKVS -Ifrontend/server $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS)) -lboost_filesystem -lcurl -lresolv -pthread

ifeq ($(shell uname -s),Darwin)
  BREW_PREFIX := $(shell brew --prefix 2>/dev/null)
  CXXFLAGS += -I$(BREW_PREFIX)/include
  LDLIBS   += -L$(BREW_PREFIX)/lib
endif

PROTOC          ?= protoc
GRPC_CPP_PLUGIN ?= $(shell which grpc_cpp_plugin)

BUILD := build
GEN   := KVS/gen
PROTO_SRC := $(GEN)/kvs.pb.cc $(GEN)/kvs.grpc.pb.cc

# frontend/server holds the HTTP stack shared by every binary
HTTP_SRC := frontend/server/http_server.cpp frontend/server/request.cpp \
            frontend/server/response.cpp frontend/server/utils.cpp \
            frontend/server/store_client.cpp frontend/server/load_balancer.cpp \
            frontend/server/mailbox.cpp

COORD_SRC    := KVS/KVScoordinator.cpp $(HTTP_SRC) $(PROTO_SRC)
WORKER_SRC   := KVS/KVSworker.cpp $(HTTP_SRC) $(PROTO_SRC)
APP_SRC      := $(wildcard frontend/server/drive.cpp frontend/server/auth.cpp)
FRONTEND_SRC := frontend/server/main.cpp $(APP_SRC) $(HTTP_SRC) $(PROTO_SRC)
SMTP_SRC     := webmail/main.cc webmail/smtp_worker.cc webmail/utils.cc $(HTTP_SRC) $(PROTO_SRC)
TEST_SRC     := tests/unit_tests.cpp $(APP_SRC) $(HTTP_SRC) $(PROTO_SRC)
BENCH_SRC    := tests/failover_bench.cpp frontend/server/store_client.cpp frontend/server/utils.cpp

objs = $(addprefix $(BUILD)/,$(addsuffix .o,$(basename $(1))))

BINS := KVS/coordinator KVS/worker frontend/frontend webmail/smtp

.PHONY: all kvs frontend webmail test bench clean clean_checkpoints run kill reset help debug
all: $(BINS)
kvs: KVS/coordinator KVS/worker
frontend: frontend/frontend
webmail: webmail/smtp

KVS/coordinator: $(call objs,$(COORD_SRC))
	$(CXX) -o $@ $^ $(LDLIBS)
KVS/worker: $(call objs,$(WORKER_SRC))
	$(CXX) -o $@ $^ $(LDLIBS)
frontend/frontend: $(call objs,$(FRONTEND_SRC))
	$(CXX) -o $@ $^ $(LDLIBS)
webmail/smtp: $(call objs,$(SMTP_SRC))
	$(CXX) -o $@ $^ $(LDLIBS)
$(BUILD)/unit_tests: $(call objs,$(TEST_SRC))
	$(CXX) -o $@ $^ $(LDLIBS)

$(BUILD)/failover_bench: $(call objs,$(BENCH_SRC))
	$(CXX) -o $@ $^ $(LDLIBS)

test: $(BUILD)/unit_tests
	./$(BUILD)/unit_tests

# Kills and restarts workers under load; takes about 6 minutes
bench: all $(BUILD)/failover_bench
	python3 tests/failover_bench.py

$(PROTO_SRC) $(GEN)/kvs.pb.h $(GEN)/kvs.grpc.pb.h &: KVS/proto/kvs.proto
	@mkdir -p $(GEN)
	$(PROTOC) -IKVS/proto --cpp_out=$(GEN) --grpc_out=$(GEN) \
	    --plugin=protoc-gen-grpc=$(GRPC_CPP_PLUGIN) $<

# Every object may include the generated headers.
$(call objs,$(sort $(COORD_SRC) $(WORKER_SRC) $(FRONTEND_SRC) $(SMTP_SRC) $(TEST_SRC))): \
    | $(GEN)/kvs.pb.h $(GEN)/kvs.grpc.pb.h

$(BUILD)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/%.o: %.cc
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

debug: CXXFLAGS += -O0 -DDEBUG
debug: all

clean_checkpoints:
	@bash KVS/clean_checkpoints.sh || echo "Failed to clean checkpoints"

clean:
	rm -rf $(BUILD) $(GEN) $(BINS)

run: all
	@bash start_all.sh

kill:
	@bash kill_all.sh

# Stop the cluster and delete all stored data
reset:
	@bash kill_all.sh --clean

help:
	@echo "make              build every binary"
	@echo "make kvs|frontend|webmail   build one component"
	@echo "make test         build and run unit tests"
	@echo "make bench        worker crash benchmark (about 6 minutes)"
	@echo "make run / kill   start or stop the local cluster (data is kept)"
	@echo "make reset        stop the cluster and delete all stored data"
	@echo "make clean        remove build output and generated code"

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
