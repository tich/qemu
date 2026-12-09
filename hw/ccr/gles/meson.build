# GLES bridge: host-side renderer (gles_host.c, wire protocol gles_wire.h) and the temporary
# TCG guest-call HLE hook (gles_hook.c) that feeds it until guest-side libs replace it.
system_ss.add(when: 'CONFIG_CCR', if_true: files('gles_host.c', 'gles_dev.c'))
# gles_hook.c is target-specific (TCG); it is added to arm_system_ss from target/arm/tcg/meson.build,
# because that source set does not exist yet when hw/ is processed.
if host_os == 'darwin'
  system_ss.add(when: 'CONFIG_CCR', if_true: declare_dependency(link_args: ['-framework', 'OpenGL']))
endif
