// SPDX-License-Identifier: GPL-2.0-or-later
//! Child-only launch steps. No allocation, locks or callbacks between
//! fork and exec. The broker and the session monitor retain their policy.
use std::io::{Error, Result};

/// Run in the workload child while /proc still refers to the outer mount.
/// The score follows fork and exec. It biases victim selection while the
/// memory cgroup bounds the session’s allocations.
pub(super) fn oom() -> Result<()> {
    // SAFETY: static path identifying only this process and fixed buffers.
    unsafe {
        let fd = libc::open(
            c"/proc/self/oom_score_adj".as_ptr(),
            libc::O_RDWR | libc::O_CLOEXEC | libc::O_NOFOLLOW,
        );
        if fd < 0 {
            return Err(Error::last_os_error());
        }
        let mut buf = [0u8; 16];
        let ok = libc::write(fd, b"500".as_ptr().cast(), 3) == 3
            && libc::lseek(fd, 0, libc::SEEK_SET) == 0
            && libc::read(fd, buf.as_mut_ptr().cast(), buf.len()) == 4
            && buf[..4] == *b"500\n";
        libc::close(fd);
        if !ok {
            return Err(Error::from_raw_os_error(libc::EIO));
        }
    }
    Ok(())
}

// This study has exactly one guest ABI. No best-effort launch elsewhere.
#[cfg(not(all(target_arch = "arm", target_endian = "little")))]
pub(super) fn protect() -> Result<()> {
    Err(Error::from_raw_os_error(libc::ENOTSUP))
}

/// Install just after PR_SET_NO_NEW_PRIVS, before dropping credentials.
/// Linux 3.10 provides seccomp through prctl. There is one thread here.
/// Its descendants inherit the filter. Browser workers have a separate,
/// stricter sandbox in the Web Engine launcher.
#[cfg(all(target_arch = "arm", target_endian = "little"))]
pub(super) fn protect() -> Result<()> {
    use libc::{
        BPF_ABS, BPF_JEQ, BPF_JMP, BPF_JSET, BPF_K, BPF_LD, BPF_RET, BPF_W, seccomp_data,
        sock_filter,
    };
    use std::mem::offset_of;

    const fn op(code: u32, k: u32, jt: u8, jf: u8) -> sock_filter {
        sock_filter {
            code: code as u16,
            jt,
            jf,
            k,
        }
    }
    const fn load(offset: usize) -> sock_filter {
        op(BPF_LD | BPF_W | BPF_ABS, offset as u32, 0, 0)
    }
    const fn eq(k: u32, yes: u8, no: u8) -> sock_filter {
        op(BPF_JMP | BPF_JEQ | BPF_K, k, yes, no)
    }
    const fn ret(k: u32) -> sock_filter {
        op(BPF_RET | BPF_K, k, 0, 0)
    }

    // EM_ARM | __AUDIT_ARCH_LE. On the little-endian ARM EABI the low
    // word of args[0] contains clone flags or the socket domain.
    const ARM: u32 = 0x4000_0028;
    const ARG0: sock_filter = load(offset_of!(seccomp_data, args));
    const NAMESPACES: u32 = (libc::CLONE_NEWNS
        | libc::CLONE_NEWUTS
        | libc::CLONE_NEWIPC
        | libc::CLONE_NEWUSER
        | libc::CLONE_NEWPID
        | libc::CLONE_NEWNET
        | libc::CLONE_NEWCGROUP
        | libc::CLONE_NEWTIME) as u32;
    // Distinguish the policy's EACCES from ordinary privilege failures
    // (EPERM) and malformed argument errors in the guest control.
    const DENY: sock_filter = ret(libc::SECCOMP_RET_ERRNO | libc::EACCES as u32);
    const ALLOW: sock_filter = ret(libc::SECCOMP_RET_ALLOW);

    macro_rules! rules {
        ($($nr:ident),+ $(,)?) => {
            &[
                load(offset_of!(seccomp_data, arch)),
                eq(ARM, 1, 0),
                ret(libc::SECCOMP_RET_KILL),
                load(offset_of!(seccomp_data, nr)),
                $(eq(libc::$nr as u32, 0, 1), DENY,)+
                // clone3 cannot expose its flags to classic BPF. Preserve
                // the 3.10 ENOSYS response so libc can fall back to clone.
                eq(libc::SYS_clone3 as u32, 0, 1),
                ret(libc::SECCOMP_RET_ERRNO | libc::ENOSYS as u32),
                eq(libc::SYS_clone as u32, 0, 4),
                ARG0,
                op(BPF_JMP | BPF_JSET | BPF_K, NAMESPACES, 0, 1),
                DENY,
                ALLOW,
                eq(libc::SYS_socket as u32, 1, 0),
                ALLOW,
                ARG0,
                eq(libc::AF_UNIX as u32, 3, 0),
                eq(libc::AF_INET as u32, 2, 0),
                eq(libc::AF_INET6 as u32, 1, 0),
                DENY,
                ALLOW,
            ]
        };
    }
    // ARM EABI uses umount2 for umount as well. Its loadable-module
    // interfaces are init_module, finit_module and delete_module.
    const RULES: &[sock_filter] = rules![
        SYS_ptrace,
        SYS_process_vm_readv,
        SYS_process_vm_writev,
        SYS_mount,
        SYS_umount2,
        SYS_pivot_root,
        SYS_unshare,
        SYS_setns,
        SYS_keyctl,
        SYS_add_key,
        SYS_request_key,
        SYS_perf_event_open,
        SYS_init_module,
        SYS_finit_module,
        SYS_delete_module,
        SYS_kexec_load,
        SYS_reboot,
        SYS_swapon,
        SYS_swapoff,
    ];
    let program = libc::sock_fprog {
        len: RULES.len() as u16,
        filter: RULES.as_ptr().cast_mut(),
    };
    // SAFETY: the kernel copies this read-only program synchronously.
    if unsafe {
        libc::prctl(
            libc::PR_SET_SECCOMP,
            libc::SECCOMP_MODE_FILTER as libc::c_ulong,
            &program as *const libc::sock_fprog,
            0,
            0,
        )
    } != 0
    {
        return Err(Error::last_os_error());
    }
    Ok(())
}
