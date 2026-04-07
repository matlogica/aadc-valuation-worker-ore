// Minimal AADC + Boost link test
// Verifies: AADC DLL links, Boost thread/filesystem link, no auto-link issues
#include <aadc/idouble.h>
#include <aadc/aadc.h>
#include <boost/thread.hpp>
#include <boost/filesystem.hpp>
#include <iostream>
#include <atomic>

std::atomic<double> threadResult{0.0};

void threadFunc() {
    idouble x(7.0);
    threadResult.store(x.val * x.val);
}

int main() {
    // Test Boost.Thread with idouble
    boost::thread t(threadFunc);
    t.join();
    std::cout << "Boost.Thread: 7*7 = " << threadResult.load() << " (expected 49)" << std::endl;

    // Test Boost.Filesystem
    auto cwd = boost::filesystem::current_path();
    std::cout << "Boost.Filesystem: cwd = " << cwd << std::endl;

    idouble x(3.14);
    std::cout << "idouble value: " << x.val << std::endl;
    std::cout << "AADC + Boost link OK" << std::endl;

    // Test recording
    auto kernel = std::make_shared<aadc::AADCFunctions<__m256d>>();
    kernel->startRecording();
    idouble a(1.0);
    auto arg = a.markAsInput();
    idouble b = a * a + 2.0 * a + 1.0;
    auto res = b.markAsOutput();
    kernel->stopRecording();

    auto ws = kernel->createWorkSpace();
    ws->setVal(arg, 3.0);
    kernel->forward(*ws);
    double fwd = ws->valp(res)[0];
    std::cout << "Forward: f(3) = " << fwd << " (expected 16)" << std::endl;

    ws->setDiff(res, 1.0);
    kernel->reverse(*ws);
    double adj = ws->diffp(arg)[0];
    std::cout << "Adjoint: f'(3) = " << adj << " (expected 8)" << std::endl;

    return (fwd == 16.0 && adj == 8.0) ? 0 : 1;
}
