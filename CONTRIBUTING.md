# Contributing to SimpleGo Phone

Thank you for considering contributing to SimpleGo Phone!

---

## Code of Conduct

This project is governed by our Code of Conduct (CODE_OF_CONDUCT.md). By participating, you are expected to uphold this code.

---

## Getting Started

### Before You Start

1. Check existing issues - Your idea might already be discussed
2. Read the documentation - Familiarize yourself with the README and the docs/ folder
3. Discuss first - For significant changes, open an issue before coding

### Types of Contributions

| Contribution | Description |
|--------------|-------------|
| Bug Reports | Found a bug? Let us know! |
| Feature Requests | Have an idea? We would love to hear it! |
| Documentation | Typos, clarifications, examples |
| Code | Bug fixes, features, refactoring |
| Hardware Testing | Test on the device (touchscreen, GO button, power, radio) |

---

## Development Setup

### Prerequisites

| Component | Version |
|-----------|---------|
| ESP-IDF | Versions follow with the first firmware commit |
| Target | ESP32-P4 with a touchscreen |

Build steps follow with the first firmware commit.

---

## Rules for Changes

1. **No secrets.** Never commit server or onion addresses of real servers, keys, passwords or personal data.
2. **Configuration at provisioning time.** Device configuration is supplied when a device is prepared, never baked into the source.
3. **English by default.** Every text in the user interface is English first; German is the second language.
4. **Small and auditable.** Keep the firmware small enough to audit; no hidden network paths.

### Commit Messages

Conventional Commits, one module per commit:

```
feat(display): add touch calibration screen
fix(button): debounce the GO button
docs(readme): describe the hardware
```

### Pull Requests

- One topic per pull request
- Describe what you tested and on which hardware
- Screenshots or photos for user interface changes
