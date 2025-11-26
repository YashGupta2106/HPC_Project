CXX = g++
CXXFLAGS = -O3 -Wall -std=c++11
LDFLAGS = -libverbs -lz

all: sender receiver aggregator n1_sender ring_node

sender: sender.o compress.o
	$(CXX) $(CXXFLAGS) -o sender sender.o compress.o $(LDFLAGS)

receiver: receiver.o compress.o
	$(CXX) $(CXXFLAGS) -o receiver receiver.o compress.o $(LDFLAGS)

aggregator: aggregator.o compress.o
	$(CXX) $(CXXFLAGS) -o aggregator aggregator.o compress.o $(LDFLAGS)

n1_sender: n1_sender.o compress.o
	$(CXX) $(CXXFLAGS) -o n1_sender n1_sender.o compress.o $(LDFLAGS)

ring_node: ring_node.o compress.o
	$(CXX) $(CXXFLAGS) -o ring_node ring_node.o compress.o $(LDFLAGS)

sender.o: sender.cpp m6_common.h compress.h
	$(CXX) $(CXXFLAGS) -c sender.cpp

receiver.o: receiver.cpp m6_common.h compress.h
	$(CXX) $(CXXFLAGS) -c receiver.cpp

aggregator.o: aggregator.cpp m6_common.h compress.h
	$(CXX) $(CXXFLAGS) -c aggregator.cpp

n1_sender.o: n1_sender.cpp m6_common.h compress.h
	$(CXX) $(CXXFLAGS) -c n1_sender.cpp

ring_node.o: ring_node.cpp m6_common.h compress.h
	$(CXX) $(CXXFLAGS) -c ring_node.cpp

compress.o: compress.cpp compress.h
	$(CXX) $(CXXFLAGS) -c compress.cpp

clean:
	rm -f sender receiver aggregator n1_sender ring_node *.o

