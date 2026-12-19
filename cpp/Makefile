CXX ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -O2

all: example test_client

example: example.cpp iroh.hpp
	$(CXX) $(CXXFLAGS) example.cpp -o example

test_client: test_client.cpp iroh.hpp
	$(CXX) $(CXXFLAGS) test_client.cpp -o test_client

test_filter: test_filter.cpp iroh_trace_rt.cpp
	$(CXX) $(CXXFLAGS) test_filter.cpp -o test_filter -ldl

test_trace: test_trace.cpp iroh.hpp iroh_trace_rt.cpp
	$(CXX) $(CXXFLAGS) test_trace.cpp -o test_trace

test_translate: test_translate.cpp iroh_translate.hpp
	$(CXX) $(CXXFLAGS) test_translate.cpp -o test_translate

test_translate_py: test_translate_py.cpp iroh_translate_py.hpp
	$(CXX) $(CXXFLAGS) test_translate_py.cpp -o test_translate_py

test_translate_iroh: test_translate_iroh.cpp iroh_translate_iroh.hpp test_translate_iroh_cases.h
	$(CXX) $(CXXFLAGS) test_translate_iroh.cpp -o test_translate_iroh

test_translate_js: test_translate_js.cpp iroh_translate_js.hpp test_translate_jspy_cases.h
	$(CXX) $(CXXFLAGS) test_translate_js.cpp -o test_translate_js

test_translate_jscpp: test_translate_jscpp.cpp iroh_translate_js.hpp test_translate_jscpp_cases.h
	$(CXX) $(CXXFLAGS) test_translate_jscpp.cpp -o test_translate_jscpp

test_translate_jsiroh: test_translate_jsiroh.cpp iroh_translate_js.hpp test_translate_jsiroh_cases.h
	$(CXX) $(CXXFLAGS) test_translate_jsiroh.cpp -o test_translate_jsiroh

test_translate_dispatch: test_translate_dispatch.cpp iroh_translate_dispatch.hpp test_translate_dispatch_cases.h
	$(CXX) $(CXXFLAGS) test_translate_dispatch.cpp -o test_translate_dispatch

test_analyze: test_analyze.cpp iroh_analyze.hpp test_analyze_cases.h iroh.hpp
	$(CXX) $(CXXFLAGS) test_analyze.cpp -o test_analyze

test_analyze_trace: test_analyze_trace.cpp iroh_analyze.hpp test_analyze_trace_cases.h iroh.hpp
	$(CXX) $(CXXFLAGS) test_analyze_trace.cpp -o test_analyze_trace

test_neurons: test_neurons.cpp iroh_analyze.hpp test_neurons_cases.h iroh.hpp
	$(CXX) $(CXXFLAGS) test_neurons.cpp -o test_neurons

# Every test binary also depends on the shared headers, so an
# edit there never leaves a stale binary behind.
test_client test_filter test_trace test_translate test_translate_py test_translate_iroh test_translate_js test_translate_jscpp test_translate_jsiroh test_translate_dispatch: iroh.hpp iroh_translate.hpp

test: test_client test_filter test_trace test_translate test_translate_py test_translate_iroh test_translate_js test_translate_jscpp test_translate_jsiroh test_translate_dispatch test_analyze test_analyze_trace test_neurons
	./test_client
	./test_filter
	./test_trace
	./test_translate
	./test_translate_py
	./test_translate_iroh
	./test_translate_js
	./test_translate_jscpp
	./test_translate_jsiroh
	./test_translate_dispatch
	./test_analyze
	./test_analyze_trace
	./test_neurons

clean:
	rm -f example test_client test_filter test_trace test_translate test_translate_py test_translate_iroh test_translate_js test_translate_jscpp test_translate_jsiroh test_translate_dispatch test_analyze test_analyze_trace test_neurons

.PHONY: all test clean
