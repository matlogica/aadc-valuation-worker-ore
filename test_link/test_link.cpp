// Minimal AADC link test — verifies AADC DLL links without Boost auto-link issues
#include <aadc/idouble.h>
#include <aadc/aadc.h>
#include <iostream>

int main() {
    idouble x(3.14);
    std::cout << "idouble value: " << x.val << std::endl;
    std::cout << "AADC link OK" << std::endl;

    // Test recording
    auto kernel = std::make_shared<aadc::AADCFunctions<__m256d>>();
    kernel->startRecording();
    idouble a(1.0);
    auto arg = a.markAsInput();
    idouble b = a * a + 2.0 * a + 1.0;
    auto res = b.markAsOutput();
    kernel->stopRecording();

    aadc::AADCWorkSpace<__m256d> ws;
    kernel->init(ws);
    ws.setVal(arg, 3.0);
    kernel->forward(ws);
    double fwd = ws.valp(res)[0];
    std::cout << "Forward: f(3) = " << fwd << " (expected 16)" << std::endl;

    ws.setDiff(res, 1.0);
    kernel->reverse(ws);
    double adj = ws.diffp(arg)[0];
    std::cout << "Adjoint: f'(3) = " << adj << " (expected 8)" << std::endl;

    return (fwd == 16.0 && adj == 8.0) ? 0 : 1;
}
