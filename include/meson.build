libfuse_headers = [ 'fuse.h', 'fuse_common.h', 'fuse_lowlevel.h',
	            'fuse_opt.h', 'cuse_lowlevel.h', 'fuse_log.h',
	            'fuse_daemonize.h', 'fuse_iomap_bpf.h' ]

if private_cfg.get('HAVE_SERVICEMOUNT', false)
  libfuse_headers += [ 'fuse_service.h' ]
endif

if private_cfg.get('FUSE_LOOPDEV_ENABLED')
  libfuse_headers += [ 'fuse_loopdev.h' ]
endif

install_headers(libfuse_headers, subdir: 'fuse3')
