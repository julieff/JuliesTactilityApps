# Slovakia Transit

Search Slovak bus and train connections together. Enter an origin and destination,
or use the stop-search buttons and select an exact stop. Date (`YYYY-MM-DD`)
and time (`HH:MM`) are optional; when omitted, the service uses its current
date and time. Stop suggestions and connections appear on a separate results
page. Select a connection to see its lines, number of changes, legs and available
transfer details, including platforms, times, directions and walking; back
returns to the results. The service does not provide intermediate
stops, distances or vehicle amenities. Select a suggested stop to return to the
search form, or use back to change the search. After going back, the last
results can be reopened from the form.

The app targets every platform published for the Tactility SDK version in its
manifest. It requires network access and a correctly set device clock. ESP
firmware must include the HTTPS certificate bundle. Simulator targets require
a trusted PEM CA bundle at one of `/etc/ssl/certs/ca-certificates.crt`,
`/etc/pki/tls/certs/ca-bundle.crt`, or `/etc/ssl/cert.pem`; the SDK does not
read the macOS Keychain. Simulator requests do not follow HTTP redirects.
**Always verify connections and platform information with [CP.sk](https://cp.sk/).**
This app is not affiliated with either service.
The app displays at most 25 stop suggestions or connections per response.

Build the platforms available on your computer from the repository root with:

```powershell
python tt.py app build --path Apps\SlovakiaTransit
```

The build reports platforms it cannot build on the current computer. To build
a single target, pass `--architecture` (for example, `--architecture esp32s3`).
Build Linux simulator targets in WSL:
`python3 tt.py app build --path Apps/SlovakiaTransit --architecture linux-aarch64`.
macOS simulator targets require a matching macOS host.

The app targets the 0.8.0-dev SDK and matching firmware. Searches run on the app
task, not the UI thread; closing during a request may take until it times out.
JSON responses are parsed with Tactility's `json-stream-module`.
