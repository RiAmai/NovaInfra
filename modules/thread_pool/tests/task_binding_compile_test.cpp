// Compile-time contract of ThreadPool task binding.
//
// Built normally, this file must compile. Built with
// NOVAINFRA_EXPECT_COMPILE_ERROR it must fail with the ThreadPool static_assert
// (see tests/CMakeLists.txt).

#include <novainfra/thread_pool/thread_pool.h>

#include <functional>
#include <memory>
#include <string>

using novainfra::threadpool::ThreadPool;

int main()
{
    ThreadPool pool;
    int value = 1;
    std::string text = "x";

    // Copies: callables taking values or const references accept lvalues.
    pool.submit([](int input) { return input; }, value).get();
    pool.submit([](const std::string &input) { return input.size(); }, text).get();
    // Move-only arguments must be passed as rvalues.
    pool.submit([](std::unique_ptr<int> input) { return *input; }, std::make_unique<int>(1)).get();
    // Reference semantics are explicit.
    pool.submit([](int &input) { ++input; }, std::ref(value)).get();
    pool.submit([](const int &input) { return input; }, std::cref(value)).get();

#ifdef NOVAINFRA_EXPECT_COMPILE_ERROR
    // A non-const reference parameter cannot bind to the pool's private copy.
    pool.submit([](int &input) { ++input; }, value);
#endif
    return value == 2 ? 0 : 1;
}
