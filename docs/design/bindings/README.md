# Trusted Bindings design

Start with the [Binding guide](../../guides/use-binding-rpc-v2.md) to build a
package. The manifest and the call protocol have independent versions.

- [Trusted Binding packages and isolation](architecture-and-sandbox.md) covers package
  identity, grants and isolation between the application and its Bindings.
- [Binding RPC v2](rpc-v2.md) defines how calls, streams, HTTP objects and
  remote handles cross that boundary.
- [Implementation checks](implementation-gates.md) maps requirements to tests.

[All subsystems](../README.md)
