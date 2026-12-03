# Patches to fetched open62541

`runtime/CMakeLists.txt` fetches open62541 (release tag `v1.4.14`) and applies the
patches in this folder in its FetchContent patch step (`apply-patch.cmake`, idempotent).
The Qt OPC UA backend plugin is not affected: it ships its own open62541 copy.

| Patch | Purpose |
|---|---|
| `open62541-structure-enum-values.patch` | `compatibleValueDataType()` accepts an (encoded) ExtensionObject for any DataType derived from `Structure` and an `Int32` for any DataType derived from `Enumeration`. A static twin publishes the structure and enumeration DataTypes of a PLC as nodes only (no registered `UA_DataType`), as the PLC does; without the patch open62541 rejects writes of whole structures and of enumeration values with `BadTypeMismatch`. |

When open62541 is updated, re-create the patch against the new tag or drop it if
upstream accepts such values.
