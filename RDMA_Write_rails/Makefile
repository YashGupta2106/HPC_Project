CXX = g++
CXXFLAGS = -O3 -Wall -std=c++11
LDFLAGS = -libverbs -lz

all: server client

server: server.o
	$(CXX) $(CXXFLAGS) -o server server.o $(LDFLAGS) -lpthread

client: client.o
	$(CXX) $(CXXFLAGS) -o client client.o $(LDFLAGS)

server.o: server.cpp common.h
	$(CXX) $(CXXFLAGS) -c server.cpp

client.o: client.cpp common.h
	$(CXX) $(CXXFLAGS) -c client.cpp

clean:
	rm -f server client *.o
