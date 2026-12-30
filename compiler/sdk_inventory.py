"""Collect the compiler's embedded SDK from the selected firmware checkout."""
from pathlib import Path

HERE = Path(__file__).resolve().parent


def sdk_headers(firmware, source):
    headers = {p.name: p for p in (firmware / "include").glob("solar_os_native*abi.h")}
    headers.update({p.name: p for p in (firmware / "include").glob("solar_os_native_client*.h")})
    headers.update({p.name: p for p in (firmware / "include").glob("solar_os_*_types_v1.h")})
    headers.update({p.name: p for p in (firmware / "include").glob("solar_os_robot*.h")})
    headers["solar_os_key_codes.h"] = firmware / "include/solar_os_key_codes.h"
    headers["solar_os_cc_abi.h"] = HERE / "include/solar_os_cc_abi.h"
    headers.update({p.name: p for p in (HERE / "sdk").glob("*.h")})
    for name in ("stddef.h", "stdbool.h", "stdarg.h"):
        if name not in headers: headers[name] = source / "include" / name
    headers["hello_library_api.h"] = firmware / "modules/examples/hello-library/main/hello_library_api.h"
    return headers
