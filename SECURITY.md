# Security

Please do not open a public issue for a security problem. Report it in private:
[Security, Report a vulnerability](https://github.com/itachi176/MLStream/security/advisories/new).

Say what can happen, how to make it happen, and the version or commit. Leave out real
passwords and addresses of cameras.

Fixes go into the newest release; older ones get none.

## Good to know

- Passwords of cameras: MLStream Studio keeps them in the keychain, never in a flow. `mlstream-flow`
  takes them from `MLSTREAM_PASSWORD`. Messages show `***` instead, with a few exceptions:
  see [Camera passwords](docs/REFERENCE.md#camera-passwords).
- A flow can run Python code (node `Python`) and send data to an address (node `Send`). Look
  at a flow from somebody else before you run it, as you would with a script.
- The engine reads videos and cameras with GStreamer. Keep it up to date:
  `brew upgrade gstreamer`.
