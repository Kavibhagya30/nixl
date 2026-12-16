# GCS backend plugin

## Overview

Object-storage backend for NIXL that reads and writes objects in a Google Cloud Storage
(GCS) bucket. It follows the same model as the OBJ (S3) plugin: a CPU buffer (`DRAM_SEG`)
is copied to or from an object (`OBJ_SEG`).

* Plugin library: `libplugin_gcs.so`. NIXL discovers the plugin from the file name, so the
  backend name to use in `create_backend` is **`gcs`** (lower case).
* Supported memory types: `DRAM_SEG`, `OBJ_SEG`.
* Local only: the backend does not talk to remote NIXL agents and has no notifications.

## Dependencies

* Google Cloud C++ Storage SDK (`google-cloud-cpp`, storage component), found through
  `pkg-config` as `google_cloud_cpp_storage`.
* Asio.
* A recent Abseil. The NIXL build rejects old system `libabsl` packages; install a recent Abseil
  from source or through vcpkg.

If the SDK or Asio is not found, the plugin is skipped in a default build. If it is requested
explicitly with `-Denable_plugins=GCS`, the build stops with an error.

## Build

```bash
# Example: SDK installed with vcpkg
export PKG_CONFIG_PATH="$HOME/vcpkg/installed/x64-linux/lib/pkgconfig:$PKG_CONFIG_PATH"
meson setup build-gcs -Denable_plugins=GCS
meson compile -C build-gcs
```

## API reference

Create the backend with the name `gcs` and the parameters below.

### Backend parameters

| Parameter | Required | Default | Meaning |
|---|---|---|---|
| `bucket` | yes | – | GCS bucket that holds the objects. Backend creation fails if it is missing or empty. |
| `num_threads` | no | `4` | Worker threads that run the blocking Google Cloud calls. Must be > 0. |
| `max_pending` | no | `256` | Maximum queued + running operations. Extra operations are rejected and the transfer fails. Must be > 0. |
| `retry_non_idempotent` | no | `false` | `false`: strict idempotency policy, a PUT is not retried. `true`: a failed PUT is retried on transient errors. Safe for NIXL WRITE (whole-object overwrite) only if a single writer uses each key. |

The bucket is **not** checked when the backend is created. A wrong bucket shows up as a
failed transfer.

## Authentication

* Real GCS: Application Default Credentials (for example `gcloud auth application-default login`
  or `GOOGLE_APPLICATION_CREDENTIALS`).
* Emulator: set `CLOUD_STORAGE_EMULATOR_ENDPOINT` (for example `http://localhost:4588`). The
  Google C++ client then talks to the emulator with anonymous credentials. Do not use
  `STORAGE_EMULATOR_HOST`; that variable is for other languages.

## Descriptors and object keys

NIXL identifies an `OBJ_SEG` region by `(addr, len, devId)`. The object key is **not** part of
that identity.

* `addr` is the **offset inside the object**. Use `0` for the whole object.
* `devId` must be **unique for every object**. Registering two different keys under one
  `devId` is rejected with `NIXL_ERR_INVALID_PARAM`; registering the same key twice is allowed.
* `metaInfo` of the registration descriptor is the object key. If it is empty, the decimal
  `devId` is used as the key.
* WRITE replaces the whole object. A write offset other than `0` is rejected right away with `NIXL_ERR_NOT_SUPPORTED`.
* READ may start at any offset: bytes `[offset, offset + len)` are read.
* A zero-length READ only checks that the object exists.

## Errors and logging

Every failed cloud call logs the bucket, the object key and the Google Cloud status
(`code=<n> message=<text>`). The transfer then ends with `NIXL_ERR_BACKEND`. Per-operation
start/finish lines are logged at debug level.

## Example usage

Python, using the NIXL Python bindings. Write one buffer to the object `my-prefix/object-1` and read
it back (`devId` 10 is unique for this object, the offset is 0):

```python
import ctypes
from nixl._api import nixl_agent, nixl_agent_config

agent = nixl_agent("agent1", nixl_agent_config(backends=[]))
agent.create_backend("GCS", {"bucket": "my-bucket"})

size = 4096
src = ctypes.create_string_buffer(b"x" * size, size)
dst = ctypes.create_string_buffer(size)
src_addr, dst_addr = ctypes.addressof(src), ctypes.addressof(dst)

agent.register_memory([(src_addr, size, 0, "")], "DRAM", backends=["GCS"])
agent.register_memory([(dst_addr, size, 0, "")], "DRAM", backends=["GCS"])
agent.register_memory([(0, size, 10, "my-prefix/object-1")], "OBJ", backends=["GCS"])

obj = agent.get_xfer_descs([(0, size, 10)], "OBJ")
for op, buf_addr in (("WRITE", src_addr), ("READ", dst_addr)):
    local = agent.get_xfer_descs([(buf_addr, size, 0)], "DRAM")
    handle = agent.initialize_xfer(op, local, obj, "agent1", backends=["GCS"])
    state = agent.transfer(handle)
    while state not in ("DONE", "ERR"):
        state = agent.check_xfer_state(handle)
    agent.release_xfer_handle(handle)
    assert state == "DONE", f"{op} ended in {state}"
```

C++: `nixl_b_params_t params = {{"bucket", "my-bucket"}}; agent.createBackend("GCS", params, backend);`

## Tests

* Unit tests (mock client, no network): `test/gtest/unit/gcs/`, built into `unit`.
* Plugin tests (emulator or real GCS): `test/gtest/plugins/gcs/`, built as `gcs_gtest`. Set
  `NIXL_GCS_BUCKET=<existing bucket>`; for an emulator also set `CLOUD_STORAGE_EMULATOR_ENDPOINT`.
  The tests write objects named `test-obj-key-<n>` and delete them afterwards.

## Known limits

* Fixed-size worker pool; operations beyond `max_pending` fail instead of waiting.
* No partial writes and no multi-part upload tuning.
* Retry behaviour for PUT depends on `retry_non_idempotent` (see above).
