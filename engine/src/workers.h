// Worker threads with a large stack, for anything that runs the rules core: card scripts can
// nest deeply (long chains, effects that summon or move cards that trigger more effects).
// std::thread can't set the size, and Windows gives new threads only about 1 MB (Linux 8 MB); a
// worker running out of it ends the app at once, with no error anywhere.
#pragma once
#include <pthread.h>

#include <cstddef>
#include <vector>

namespace ygoe {

constexpr size_t WORKER_STACK = 32u << 20;

// Runs work(0) .. work(n-1) on n threads and waits for them all.
template<class F>
void run_workers(unsigned n, F& work) {
	struct Arg {
		F* work;
		unsigned tid;
	};
	std::vector<Arg> args(n);
	std::vector<pthread_t> ids(n);
	std::vector<bool> started(n, false);
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, WORKER_STACK);
	for(unsigned t = 0; t < n; ++t) {
		args[t] = Arg{&work, t};
		started[t] = pthread_create(&ids[t], &attr, [](void* p) -> void* {
			auto* a = static_cast<Arg*>(p);
			(*a->work)(a->tid);
			return nullptr;
		}, &args[t]) == 0;
		// no thread (out of resources): do this share of the work here
		if(!started[t])
			work(t);
	}
	pthread_attr_destroy(&attr);
	for(unsigned t = 0; t < n; ++t)
		if(started[t])
			pthread_join(ids[t], nullptr);
}

}  // namespace ygoe
