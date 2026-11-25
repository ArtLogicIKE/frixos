# Security policy

## Reporting a vulnerability

Please report security problems in the Frixos firmware, its web interface or buyfrixos.com by email to
**support@buyfrixos.com**, with "Security" in the subject line. Do not open a public GitHub issue for them.

Helpful details:

- the firmware version (shown in the clock's web interface) and the model;
- what an attacker can do, and the steps to reproduce it;
- whether you know of it being exploited.

We will confirm that we received your report, keep you updated while we work on it, and credit you in the
release notes if you would like that. Please give us a reasonable time to ship a fix before you publish details.

## Supported versions

Security fixes go into the latest firmware release. Clocks receive it over the air; updates are checked against
signed manifests before they are installed. Older releases do not get separate patches.

## Scope

- Firmware in this repository (`main/`, `spiffs/`) and the clock's local web interface and API.
- The update service the clocks contact, and buyfrixos.com.

The Python files under `tools/` are development helpers that are not shipped to clocks.
