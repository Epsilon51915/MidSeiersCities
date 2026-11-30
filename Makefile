CXX := g++
CXXFLAGS := -std=c++20 -Wall -Wextra -Wpedantic -O2 -Iinclude
RAYLIB_LIBS ?= -lraylib -lGL -lm -lpthread -ldl -lrt -lX11

all: bin/civ_server bin/civ_client

gui: bin/civ_gui_client

bin/civ_server: src/server_main.cpp src/game_state.cpp src/net_socket.cpp include/protocol.hpp include/game_state.hpp include/net_socket.hpp
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) src/server_main.cpp src/game_state.cpp src/net_socket.cpp -o bin/civ_server

bin/civ_client: src/client_main.cpp src/net_socket.cpp include/protocol.hpp include/net_socket.hpp
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) src/client_main.cpp src/net_socket.cpp -o bin/civ_client

bin/civ_gui_client: src/gui_client_main.cpp src/net_socket.cpp include/protocol.hpp include/net_socket.hpp
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) src/gui_client_main.cpp src/net_socket.cpp $(RAYLIB_LIBS) -o bin/civ_gui_client

clean:
	rm -rf bin build

.PHONY: all gui clean
