# The compiler's start-up files would bring static constructors with them; the
# bootloader has its own start. PlatformIO passes this flag to the compiler
# only when it stands in build_flags.
Import("env")  # noqa: F821
env.Append(LINKFLAGS=["-nostartfiles"])  # noqa: F821
