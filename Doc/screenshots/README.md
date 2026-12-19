# WebUI screenshots

The PNGs in `Doc/Images/` are screenshots of the current 2.0.2 HTML/JavaScript, rendered with sanitized local example responses. They are not live hardware measurements. No firmware compilation or physical door actions are performed.

## Reproduce

Requirements: Node.js, Playwright and Microsoft Edge. Make the Playwright module available to Node.js (or set `PLAYWRIGHT_MODULE` to its installed module directory), then run from the repository root:

```sh
node Doc/screenshots/capture.cjs
```

The script intercepts every browser request and serves the repository's WebUI with fixtures. It rejects command and I/O requests. It writes 14 PNG files to `Doc/Images/`, uses a 1440 × 1000 viewport and captures both German and English views. JavaScript runtime errors fail the capture.

Use the same `Doc/Images/...` spelling and case in README links; GitHub paths are case-sensitive.
