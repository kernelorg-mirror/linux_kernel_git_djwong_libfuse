examples = [ 'passthrough', 'passthrough_fh',
             'hello', 'hello_ll',
             'printcap', 'ioctl_client', 'ioctl_ll_client', 'poll_client',
             'ioctl', 'ioctl_ll', 'cuse', 'cuse_client' ]

if not platform.endswith('bsd') and platform != 'dragonfly'
    examples += [ 'passthrough_ll', 'hello_ll_uds' ]

    # According to Conrad Meyer <cem@freebsd.org>, FreeBSD doesn't
    # support mounting files, This is enforced in vfs_domount_first()
    # with the v_type != VDIR check.
    examples += [ 'null' ]
endif

threaded_examples = [ 'notify_inval_inode',
                      'invalidate_path',
                      'notify_store_retrieve',
                      'notify_inval_entry',
                      'poll' ]

foreach ex : examples
    executable(ex, ex + '.c',
               dependencies: [ libfuse_dep ],
               install: false)
endforeach


foreach ex : threaded_examples
    executable(ex, ex + '.c',
               dependencies: [ thread_dep, libfuse_dep ],
               install: false)
endforeach

if platform != 'dragonfly' and add_languages('cpp', required : false)
    hp_sources = ['passthrough_hp.cc']
    hp_deps = [ thread_dep, libfuse_dep ]

    if private_cfg.get('HAVE_IOMAP_BPF', false)
        bpf_source_file = files('fake_iomap.bpf.c')
        bpf_object_file = 'fake_iomap.bpf.o'
        bpf_header_file = 'fake_iomap.skel.h'

        # compile .bpf.c file to .bpf.o file
        bpf_compile_target = custom_target(
            'compile-bpf-object',
            output: bpf_object_file,
            input: bpf_source_file,
            command: [
                clang, '--target=bpf', '-Wall', '-O2', '-g',
                '-I', private_cfg.get('VMLINUX_H_DIR'),
                '-I', '../include/',
                '-I', '/usr/include/',
                '-c', '@INPUT@',
                '-o', '@OUTPUT@',
            ],
            depend_files: ['../include/fuse_iomap_bpf.h']
        )

        # generate _skel.h file for use by C programs
        bpf_skeleton_header = custom_target(
            'generate-bpf-skeleton',
            output: bpf_header_file,
            capture: true, # these two lines of oddness are what passes for "> $@" now
            input: bpf_compile_target, # bpftool gen produces a .h from a .o file?!
            command: [
                bpftool, 'gen', 'skeleton', '@INPUT@',
            ],
            depends: [bpf_compile_target]
        )

        hp_sources += [ bpf_skeleton_header ]
        hp_deps += [ libbpf_dep ]
    endif

    executable('passthrough_hp', hp_sources,
               dependencies: hp_deps,
               install: false)
    executable('memfs_ll', 'memfs_ll.cc',
               dependencies: [ thread_dep, libfuse_dep ],
               cpp_args : '-std=c++20',
               install: false)
endif

# TODO: Link passthrough_fh with ulockmgr if available
