#pragma once
// aadc-ng port shim. The AADC 1.x SDK header <aadc/aadc_std_type_traits.h> no longer
// exists; everything it used to provide (the active types, the AAD_* macros,
// the boost/std interop rows, the `aadc::` compat namespace) is now assembled
// in ql/types.hpp on top of <aadcNG/aadcNG.h>. Forward there so 1.x-shaped
// includes across QL/ORE and this repo keep resolving unedited.
#include <ql/types.hpp>
