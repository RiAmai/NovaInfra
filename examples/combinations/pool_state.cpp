#include <novainfra/state_machine/runtime.h>
#include <novainfra/state_machine/state_machine.h>
#include <novainfra/thread_pool/thread_pool.h>
#include <iostream>

struct Idle {
};
struct Ready {
};
struct Start {
};
struct Definition {
    auto operator()() const
    {
        using namespace novainfra::statemachine;
        return make_transition_table(*state<Idle> + event<Start> = state<Ready>);
    }
};

int main()
{
    novainfra::threadpool::ThreadPool pool({1, 8, {}, {}});
    novainfra::statemachine::StateMachine<Definition> machine;
    novainfra::statemachine::RuntimeOptions options;
    options.executor = [&pool](auto task) { return pool.tryPost(std::move(task)); };
    novainfra::statemachine::StateMachineRuntime runtime(machine, options);
    if (runtime.post(Start{}) != novainfra::statemachine::PostStatus::ACCEPTED)
        return 1;
    runtime.shutdown(novainfra::statemachine::ShutdownMode::DRAIN);
    runtime.waitIdle();
    pool.shutdown();
    const bool ready = machine.is(novainfra::statemachine::state<Ready>);
    std::cout << (ready ? "ready\n" : "unexpected state\n");
    return ready ? 0 : 2;
}
