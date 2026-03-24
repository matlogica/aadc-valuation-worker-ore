// Minimal compile test for OREValuationWorker type alias
#include <gtest/gtest.h>
#include <orea/aadc/OREValuationWorker.hpp>

TEST(OREValuationWorkerTest, TypeExists) {
    // Verify the type alias compiles and is the expected size
    static_assert(sizeof(ore::analytics::OREValuationWorker) > 0,
                  "OREValuationWorker must be a concrete type");
}
