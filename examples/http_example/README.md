# HTTP Example

This example starts up an HTTP server and an HTTP client that connects to said server. The client sends a JSON message to which the server responds and then quits.

This demonstrates the following concepts:
* Defining and using serializers
* How to set up an HTTP server
* How to set up an HTTP client using the `ClientFactory`

## Command Line Arguments

```shell
-a, --address, "Address to bind to, e.g. 127.0.0.1"
-v, --verbose, "Increase logging for each -v"
-s, --silent, "No output"
```

