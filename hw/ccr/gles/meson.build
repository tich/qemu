# GLES bridge: host-side renderer (gles_host.c, wire protocol gles_wire.h) and the ccr-gles MMIO
# device (gles_dev.c) fed by the guest libs in guest/.
system_ss.add(when: 'CONFIG_CCR', if_true: files('gles_host.c', 'gles_dev.c'))
if host_os == 'darwin'
  system_ss.add(when: 'CONFIG_CCR', if_true: declare_dependency(link_args: ['-framework', 'OpenGL']))
endif
