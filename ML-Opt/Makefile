CXX = g++
CXXFLAGS = -Wall -O2 -g -DHAS_ONNX_RUNTIME
LDFLAGS = -libverbs -lonnxruntime

all: rdma_server rdma_client

rdma_server: rdma_server.cpp rdma_common.h
	$(CXX) $(CXXFLAGS) -o rdma_server rdma_server.cpp -libverbs

rdma_client: rdma_client.cpp rdma_common.h telemetry.h inference.h
	$(CXX) $(CXXFLAGS) -o rdma_client rdma_client.cpp $(LDFLAGS)

sweep: rdma_client rdma_server
	python3 run_sweep.py

train:
	python3 train_model.py

clean:
	rm -f rdma_server rdma_client *.o *.jsonl *.dat model.onnx

.PHONY: all clean