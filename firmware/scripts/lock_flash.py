# S2: tools/safe_write.py is the only flash write path (plan section 4).
# platform-espressif32 builder/main.py wires the erase and erase_upload targets to $ERASECMD,
# which runs esptool over the whole chip whatever upload_protocol says. Replace it with a stub
# that refuses. Runs as a post: script, so it overrides what main.py set.
Import("env")  # noqa: F821  (provided by PlatformIO SCons)

MSG = "erase disabled: use tools/shipwright_flash.py"
env.Replace(  # noqa: F821
    ERASECMD='sh -c \'echo "%s"; exit 1\'' % MSG,
    ERASEFLAGS="",
)
