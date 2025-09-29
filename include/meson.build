libfuse_headers = [ 'fuse.h', 'fuse_common.h', 'fuse_lowlevel.h',
	            'fuse_opt.h', 'cuse_lowlevel.h', 'fuse_log.h' ]

if private_cfg.get('FUSE_LOOPDEV_ENABLED')
  libfuse_headers += [ 'fuse_loopdev.h' ]
endif

install_headers(libfuse_headers, subdir: 'fuse3')
