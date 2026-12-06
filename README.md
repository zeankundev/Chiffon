<img width="1396" height="404" alt="image" src="https://github.com/user-attachments/assets/3a527007-f556-43cf-86a2-f10c9f621caa" />

# Chiffon
A Unix-like **hybrid kernel** + build-your-own-operating system for aarch64, x86_64, and 32-bit x86.

## Building & Running
To build the `demo` environment, only run this.
```bash
make run      # Standard boot: serial console (UART)
make run-gfx  # Graphical boot: framebuffer window + keyboard
make run ARCH=x86  # 32-bit x86 PC target (PAE/NX CPU required)
```

To build your own environment, either run any of these commands.
```bash
make run ENV=<my-env>     # Standard boot: serial console (UART)
make run-gfx ENV=<my-env>  # Graphical boot: framebuffer window + keyboard
```

### Replicating my setup?
If you want to fully replicate my host + OS testing environment, it's best that you should use **Ubuntu 26.04** to build the entirety of Chiffon, alongside Visual Studio Code + OpenAI Codex/Claude Code. Optionally, if you want to replicate my test environment, a handy script called `build-milkos2-userland.sh` should be able to make everything it needs to make your own, fully functioning milkOS build bootable on **VirtualBox**.

## Contributing with AI
Yes, you are **allowed and encouraged** to deliver AI-generated code changes. Please verify and document implementation details in [AGENTS.md](AGENTS.md) and [PLAN.md](PLAN.md).
