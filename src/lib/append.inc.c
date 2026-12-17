/* Stage changes to existing ZIPs beside the original and publish on close.
 * The same transaction replaces an archive opened with ZIP_TRUNCATE. A new
 * archive is written under its final name and tracked as the stage, so a
 * failed close or zip_discard removes it. */

#ifdef _WIN32
typedef DWORD (WINAPI *otezip_get_security_info)(HANDLE, SE_OBJECT_TYPE,
	SECURITY_INFORMATION, PSID *, PSID *, PACL *, PACL *, PSECURITY_DESCRIPTOR *);
typedef BOOL (WINAPI *otezip_get_descriptor_control)(PSECURITY_DESCRIPTOR,
	PSECURITY_DESCRIPTOR_CONTROL, LPDWORD);
typedef BOOL (WINAPI *otezip_get_descriptor_sacl)(PSECURITY_DESCRIPTOR, LPBOOL, PACL *, LPBOOL);

typedef struct {
	PSECURITY_DESCRIPTOR descriptor;
	PSID owner, group;
	PACL dacl, label;
	SECURITY_DESCRIPTOR_CONTROL control;
} otezip_win_security;
#endif

typedef struct otezip_append {
	FILE *original;
	char *path;
	char *stage;
	uint32_t original_offset;
	int replace; /* ZIP_TRUNCATE: publish even without new entries */
	int created; /* stage is the new archive itself, kept on success */
#ifdef _WIN32
	BY_HANDLE_FILE_INFORMATION stat, stage_stat;
	HANDLE lock;
	HMODULE security_module;
	otezip_get_security_info get_security;
	otezip_get_descriptor_control get_control;
	otezip_get_descriptor_sacl get_sacl;
	otezip_win_security security;
#else
	struct stat stat, stage_stat;
#endif
} otezip_append;

#ifdef _WIN32
static size_t otezip_sid_len(PSID sid) {
	const SID *s = sid;
	return offsetof (SID, SubAuthority) + s->SubAuthorityCount * sizeof (DWORD);
}

static int otezip_same_sid(PSID a, PSID b) {
	if (!a || !b) {
		return a == b;
	}
	size_t len = otezip_sid_len (a);
	return len == otezip_sid_len (b) && memcmp (a, b, len) == 0;
}

static int otezip_same_acl(PACL a, PACL b) {
	if (!a || !b) {
		return a == b;
	}
	if (a->AceCount != b->AceCount) {
		return 0;
	}
	size_t pos = sizeof (ACL);
	/* Compare ACE bytes and ignore unused capacity in the returned ACLs. */
	for (unsigned i = 0; i < a->AceCount; i++) {
		if (pos + sizeof (ACE_HEADER) > a->AclSize || pos + sizeof (ACE_HEADER) > b->AclSize) {
			return 0;
		}
		const ACE_HEADER *ace = (const ACE_HEADER *)((const uint8_t *)a + pos);
		const ACE_HEADER *other = (const ACE_HEADER *)((const uint8_t *)b + pos);
		/* The inheritance marker does not change file access. */
		if (ace->AceSize != other->AceSize || ace->AceSize < sizeof (ACE_HEADER) ||
			pos + ace->AceSize > a->AclSize || pos + ace->AceSize > b->AclSize ||
			ace->AceType != other->AceType ||
			((ace->AceFlags ^ other->AceFlags) & ~INHERITED_ACE) != 0 ||
			memcmp (ace + 1, other + 1, ace->AceSize - sizeof (ACE_HEADER)) != 0) {
			return 0;
		}
		pos += ace->AceSize;
	}
	return 1;
}

static int otezip_win_no_dynamic_access(const otezip_append *append, HANDLE handle) {
	PSECURITY_DESCRIPTOR descriptor = NULL;
	PACL sacl = NULL;
	BOOL present, defaulted;
	/* Resource attributes and central access policy rules can affect access
	 * beyond the DACL and mandatory integrity label. */
	int ok = append->get_security (handle, SE_FILE_OBJECT,
		ATTRIBUTE_SECURITY_INFORMATION | SCOPE_SECURITY_INFORMATION, NULL, NULL, NULL, NULL,
		&descriptor) == ERROR_SUCCESS && descriptor &&
		append->get_sacl (descriptor, &present, &sacl, &defaulted) &&
		(!present || !sacl || sacl->AceCount == 0);
	if (descriptor) {
		LocalFree (descriptor);
	}
	return ok;
}

static int otezip_win_read_security(const otezip_append *append, HANDLE handle, otezip_win_security *security) {
	BOOL present, defaulted;
	DWORD revision;
	return otezip_win_no_dynamic_access (append, handle) &&
		append->get_security (handle, SE_FILE_OBJECT,
		OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION |
		LABEL_SECURITY_INFORMATION, &security->owner, &security->group, &security->dacl,
		NULL, &security->descriptor) == ERROR_SUCCESS && security->descriptor &&
		append->get_sacl (security->descriptor, &present, &security->label, &defaulted) &&
		append->get_control (security->descriptor, &security->control, &revision);
}

static int otezip_win_same_security(const otezip_append *append, HANDLE handle) {
	otezip_win_security now = { 0 };
	const otezip_win_security *old = &append->security;
	int ok = otezip_win_read_security (append, handle, &now) &&
		((old->control ^ now.control) & (SE_DACL_PROTECTED | SE_SACL_PROTECTED)) == 0 &&
		otezip_same_sid (old->owner, now.owner) && otezip_same_sid (old->group, now.group) &&
		otezip_same_acl (old->dacl, now.dacl) && otezip_same_acl (old->label, now.label);
	if (now.descriptor) {
		LocalFree (now.descriptor);
	}
	return ok;
}

static int otezip_win_snapshot_security(otezip_append *append, HANDLE original) {
	append->security_module = LoadLibraryExW (L"advapi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!append->security_module) {
		return 0;
	}
	append->get_security = (otezip_get_security_info)(void (*)(void))
		GetProcAddress (append->security_module, "GetSecurityInfo");
	append->get_control = (otezip_get_descriptor_control)(void (*)(void))
		GetProcAddress (append->security_module, "GetSecurityDescriptorControl");
	append->get_sacl = (otezip_get_descriptor_sacl)(void (*)(void))
		GetProcAddress (append->security_module, "GetSecurityDescriptorSacl");
	return append->get_security && append->get_control && append->get_sacl &&
		otezip_win_read_security (append, original, &append->security);
}

static int otezip_win_unnamed_stream_only(HANDLE handle) {
	static const WCHAR name[] = L"::$DATA";
	union {
		FILE_STREAM_INFO info;
		uint8_t bytes[64];
	} stream;
	/* An alternate data stream can carry access metadata such as MOTW. */
	if (!GetFileInformationByHandleEx (handle, FileStreamInfo, &stream, sizeof (stream))) {
		return GetLastError () == ERROR_HANDLE_EOF;
	}
	return stream.info.NextEntryOffset == 0 &&
		stream.info.StreamNameLength == sizeof (name) - sizeof (WCHAR) &&
		memcmp (stream.bytes + offsetof (FILE_STREAM_INFO, StreamName), name, sizeof (name) - sizeof (WCHAR)) == 0;
}

static FILE *otezip_append_stream(HANDLE handle, const char *mode) {
	if (handle == INVALID_HANDLE_VALUE) {
		return NULL;
	}
	int fd = _open_osfhandle ((intptr_t)handle, _O_BINARY | _O_RDWR | _O_NOINHERIT);
	if (fd < 0) {
		CloseHandle (handle);
		return NULL;
	}
	FILE *fp = _fdopen (fd, mode);
	if (!fp) {
		_close (fd);
	}
	return fp;
}

static FILE *otezip_open_append(const char *path) {
	return otezip_append_stream (CreateFileA (path, GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL), "r+b");
}
#elif defined(__wasi__)
static FILE *otezip_open_append(const char *path) {
	/* Atomic append needs file ownership and descriptor operations. */
	(void)path;
	return NULL;
}
#else
static FILE *otezip_open_append(const char *path) {
	int fd = open (path, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		return NULL;
	}
	FILE *fp = fdopen (fd, "r+b");
	if (!fp) {
		close (fd);
	}
	return fp;
}
#endif

static FILE *otezip_open_new_zip(const char *path) {
#ifdef _WIN32
	return otezip_append_stream (CreateFileA (path, GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL), "w+b");
#else
	int fd = open (path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
	if (fd < 0) {
		return NULL;
	}
	FILE *fp = fdopen (fd, "w+b");
	if (!fp) {
		close (fd);
	}
	return fp;
#endif
}

static void otezip_append_unlock(otezip_append *append) {
	if (append->original) {
		fclose (append->original);
		append->original = NULL;
	}
#ifdef _WIN32
	if (append->lock) {
		ReleaseSemaphore (append->lock, 1, NULL);
		CloseHandle (append->lock);
		append->lock = NULL;
	}
#endif
}

static int otezip_stage_matches(const otezip_append *append) {
	if (!append->stage) {
		return 0;
	}
#ifdef _WIN32
	HANDLE handle = CreateFileA (append->stage, FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	if (handle == INVALID_HANDLE_VALUE) {
		return 0;
	}
	BY_HANDLE_FILE_INFORMATION now;
	int ok = GetFileInformationByHandle (handle, &now);
	CloseHandle (handle);
	return ok && now.dwVolumeSerialNumber == append->stage_stat.dwVolumeSerialNumber &&
		now.nFileIndexLow == append->stage_stat.nFileIndexLow &&
		now.nFileIndexHigh == append->stage_stat.nFileIndexHigh;
#else
	struct stat now;
	return lstat (append->stage, &now) == 0 && now.st_dev == append->stage_stat.st_dev &&
		now.st_ino == append->stage_stat.st_ino;
#endif
}

static void otezip_append_free(otezip_append *append) {
	if (!append) {
		return;
	}
	otezip_append_unlock (append);
	if (otezip_stage_matches (append)) {
		unlink (append->stage);
	}
#ifdef _WIN32
	if (append->security.descriptor) {
		LocalFree (append->security.descriptor);
	}
	if (append->security_module) {
		FreeLibrary (append->security_module);
	}
#endif
	free (append->stage);
	free (append->path);
	free (append);
}

/* Replacing an archive may drop other hard links, as unlinking it would;
 * appending must keep every name on the same contents. */
static int otezip_append_snapshot(otezip_input *input, const char *path, int replace) {
	otezip_append *append = calloc (1, sizeof (*append));
	if (!append) {
		return -1;
	}
	input->append = append;
	append->replace = replace;
#ifdef _WIN32
	(void)path;
	HANDLE original = (HANDLE)_get_osfhandle (_fileno (input->fp));
	if (!GetFileInformationByHandle (original, &append->stat) ||
		GetFileType (original) != FILE_TYPE_DISK ||
		(append->stat.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_ENCRYPTED)) ||
		(!replace && append->stat.nNumberOfLinks != 1)) {
		return -1;
	}
	/* Keep the writer serialized while the source handle is closed for
	 * MoveFileExA. Use the file identity so aliases share the same lock. */
	char name[96];
	snprintf (name, sizeof (name), "Local\\otezip-append-%08lx-%08lx-%08lx",
		(unsigned long)append->stat.dwVolumeSerialNumber,
		(unsigned long)append->stat.nFileIndexHigh,
		(unsigned long)append->stat.nFileIndexLow);
	HANDLE lock = CreateSemaphoreA (NULL, 1, 1, name);
	if (!lock || WaitForSingleObject (lock, 0) != WAIT_OBJECT_0) {
		if (lock) {
			CloseHandle (lock);
		}
		return -1;
	}
	append->lock = lock;
	if (!GetFileInformationByHandle (original, &append->stat) ||
		(!replace && append->stat.nNumberOfLinks != 1) || (append->stat.dwFileAttributes & FILE_ATTRIBUTE_ENCRYPTED) ||
		!otezip_win_unnamed_stream_only (original) || !otezip_win_snapshot_security (append, original)) {
		return -1;
	}
	input->size = ((uint64_t)append->stat.nFileSizeHigh << 32) | append->stat.nFileSizeLow;
	DWORD size = GetFinalPathNameByHandleA (original, NULL, 0, FILE_NAME_NORMALIZED);
	if (size && size < MAXDWORD) {
		/* Allow for the ANSI call counting the terminator on success. */
		size++;
		append->path = malloc (size);
		if (append->path) {
			DWORD len = GetFinalPathNameByHandleA (original, append->path, size, FILE_NAME_NORMALIZED);
			if (!len || len >= size) {
				return -1;
			}
		}
	}
#else
	int fd = fileno (input->fp);
#if !defined(__wasi__)
	if (flock (fd, LOCK_EX | LOCK_NB) != 0) {
		return -1;
	}
#endif
	if (fstat (fd, &append->stat) != 0 || !S_ISREG (append->stat.st_mode) ||
		(!replace && append->stat.st_nlink != 1) || append->stat.st_size < 0) {
		return -1;
	}
	input->size = (uint64_t)append->stat.st_size;
	append->path = realpath (path, NULL);
#endif
	return append->path? 0: -1;
}

static int otezip_track_created(otezip_input *input, const char *path) {
	otezip_append *append = calloc (1, sizeof (*append));
	if (!append) {
		return -1;
	}
	input->append = append;
	append->created = 1;
	size_t len = strlen (path) + 1;
	append->stage = malloc (len);
	if (!append->stage) {
		return -1;
	}
	memcpy (append->stage, path, len);
#ifdef _WIN32
	if (!GetFileInformationByHandle ((HANDLE)_get_osfhandle (_fileno (input->fp)), &append->stage_stat)) {
#else
	if (fstat (fileno (input->fp), &append->stage_stat) != 0) {
#endif
		/* Without its identity the file cannot be removed safely later */
		unlink (path);
		return -1;
	}
	return 0;
}

static int otezip_append_unchanged(const otezip_append *append) {
#ifdef _WIN32
	HANDLE handle = CreateFileA (append->path, FILE_READ_ATTRIBUTES | READ_CONTROL,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	if (handle == INVALID_HANDLE_VALUE) {
		return 0;
	}
	BY_HANDLE_FILE_INFORMATION now;
	int ok = GetFileInformationByHandle (handle, &now) && otezip_win_same_security (append, handle) &&
		otezip_win_unnamed_stream_only (handle);
	CloseHandle (handle);
	const BY_HANDLE_FILE_INFORMATION *old = &append->stat;
	return ok && now.dwVolumeSerialNumber == old->dwVolumeSerialNumber &&
		now.nFileIndexLow == old->nFileIndexLow && now.nFileIndexHigh == old->nFileIndexHigh &&
		now.nNumberOfLinks == old->nNumberOfLinks && now.dwFileAttributes == old->dwFileAttributes &&
		now.nFileSizeLow == old->nFileSizeLow && now.nFileSizeHigh == old->nFileSizeHigh &&
		CompareFileTime (&now.ftLastWriteTime, &old->ftLastWriteTime) == 0;
#else
	struct stat now;
	const struct stat *old = &append->stat;
	if (lstat (append->path, &now) != 0 || now.st_dev != old->st_dev ||
		now.st_ino != old->st_ino || now.st_size != old->st_size || now.st_nlink != old->st_nlink ||
		now.st_mtime != old->st_mtime || now.st_ctime != old->st_ctime) {
		return 0;
	}
#ifdef __APPLE__
	return now.st_mtimespec.tv_nsec == old->st_mtimespec.tv_nsec &&
		now.st_ctimespec.tv_nsec == old->st_ctimespec.tv_nsec;
#else
	return now.st_mtim.tv_nsec == old->st_mtim.tv_nsec && now.st_ctim.tv_nsec == old->st_ctim.tv_nsec;
#endif
#endif
}

static FILE *otezip_append_temp(otezip_append *append) {
	const char suffix[] = ".otezip-XXXXXX";
#ifdef _WIN32
	const char *leaf = strrchr (append->path, '\\');
#else
	const char *leaf = strrchr (append->path, '/');
#endif
	size_t dir = leaf? (size_t)(leaf - append->path) + 1: 0;
	char *stage = malloc (dir + sizeof (suffix));
	if (!stage) {
		return NULL;
	}
	memcpy (stage, append->path, dir);
	memcpy (stage + dir, suffix, sizeof (suffix));
	FILE *fp = NULL;
#ifdef _WIN32
	if (_mktemp_s (stage, dir + sizeof (suffix)) == 0) {
		SECURITY_ATTRIBUTES attrs = { sizeof (attrs), append->security.descriptor, FALSE };
		HANDLE handle = CreateFileA (stage, GENERIC_READ | GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_DELETE, &attrs, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
		if (handle == INVALID_HANDLE_VALUE) {
			free (stage);
			return NULL;
		}
		if (GetFileInformationByHandle (handle, &append->stage_stat)) {
			append->stage = stage;
			if (otezip_win_same_security (append, handle) &&
				!(append->stage_stat.dwFileAttributes & FILE_ATTRIBUTE_ENCRYPTED)) {
				return otezip_append_stream (handle, "w+b");
			}
		}
		CloseHandle (handle);
	}
#elif !defined(__wasi__)
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__)
	int fd = mkostemp (stage, O_CLOEXEC);
#else
	int fd = mkstemp (stage);
#endif
	if (fd >= 0) {
		if (fstat (fd, &append->stage_stat) == 0) {
			append->stage = stage;
#if !defined(__linux__) && !defined(__APPLE__) && !defined(__FreeBSD__)
			if (fcntl (fd, F_SETFD, FD_CLOEXEC) != 0) {
				close (fd);
				return NULL;
			}
#endif
			fp = fdopen (fd, "w+b");
		}
		if (!fp) {
			close (fd);
		}
	}
#endif
	if (!append->stage) {
		free (stage);
	}
	return fp;
}

#ifndef _WIN32
/* Keep the temporary native ACL private until its contents are complete. */
static int otezip_clear_stage_acl(int fd) {
#ifdef __APPLE__
	acl_t acl = acl_init (0);
	if (!acl) {
		return -1;
	}
	int ret = acl_set_fd_np (fd, acl, ACL_TYPE_EXTENDED);
	int error = errno;
	acl_free (acl);
	return ret == 0 || error == ENOTSUP? 0: -1;
#elif defined(__linux__)
	if (fremovexattr (fd, "system.posix_acl_access") != 0 && errno != ENODATA && errno != ENOTSUP) {
		return -1;
	}
	return 0;
#else
	(void)fd;
	/* No ACL would be created on WASI by its file API. */
#if defined(__wasi__)
	return 0;
#else
	return -1;
#endif
#endif
}

#if defined(__linux__)
static int otezip_copy_linux_xattr(int original, int stage, const char *name) {
	/* These are signatures or privileges tied to the original contents. */
	if (!strcmp (name, "security.capability") || !strcmp (name, "security.ima") ||
		!strcmp (name, "security.evm")) {
		return -1;
	}
	ssize_t size = fgetxattr (original, name, NULL, 0);
	if (size < 0) {
		return -1;
	}
	void *value = malloc (size? (size_t)size: 1u);
	if (!value) {
		return -1;
	}
	int ret = -1;
	if (fgetxattr (original, name, value, (size_t)size) == size) {
		ret = fsetxattr (stage, name, value, (size_t)size, 0);
		if (ret != 0 && fgetxattr (stage, name, NULL, 0) == size) {
			/* A policy label can already be correct yet forbid resetting it. */
			void *current = malloc (size? (size_t)size: 1u);
			if (current && fgetxattr (stage, name, current, (size_t)size) == size &&
				memcmp (value, current, (size_t)size) == 0) {
				ret = 0;
			}
			free (current);
		}
	}
	free (value);
	return ret;
}
#endif

static int otezip_copy_append_metadata(int original, int stage, int staging) {
#ifdef __APPLE__
	return fcopyfile (original, stage, NULL, staging? COPYFILE_XATTR: COPYFILE_ACL | COPYFILE_XATTR);
#elif defined(__linux__)
	ssize_t size = flistxattr (original, NULL, 0);
	if (size <= 0) {
		return size == 0 || errno == ENOTSUP? 0: -1;
	}
	char *names = malloc ((size_t)size);
	if (!names) {
		return -1;
	}
	int ret = -1;
	if (flistxattr (original, names, (size_t)size) == size) {
		ret = 0;
		for (const char *name = names; name < names + size; name += strlen (name) + 1u) {
			/* The ACL stays private during the copy. Source MAC labels must
			 * already apply before the first byte is staged. */
			if (staging && strncmp (name, "security.", 9)) {
				continue;
			}
			if (otezip_copy_linux_xattr (original, stage, name) != 0) {
				ret = -1;
				break;
			}
		}
	}
	free (names);
	return ret;
#else
	(void)original;
	(void)stage;
	(void)staging;
	return 0;
#endif
}
#endif

static int otezip_stage_append(zip_t *za, uint32_t offset) {
	otezip_append *append = za->input->append;
	if (!otezip_append_unchanged (append)) {
		return -1;
	}
	FILE *stage = otezip_append_temp (append);
	if (!stage) {
		return -1;
	}
#ifndef _WIN32
	if (otezip_clear_stage_acl (fileno (stage)) != 0 ||
		otezip_copy_append_metadata (fileno (za->fp), fileno (stage), 1) != 0) {
		fclose (stage);
		return -1;
	}
#endif
	FILE *original = za->fp;
	if (otezip_seek (original, 0, SEEK_SET) != 0) {
		fclose (stage);
		return -1;
	}
	/* Copy only the existing local records. The central directory will be
	 * written by the normal finalizer after all changes have succeeded. */
	uint8_t buf[65536];
	for (uint32_t left = offset; left;) {
		size_t n = left < sizeof (buf)? left: sizeof (buf);
		if (fread (buf, 1, n, original) != n || fwrite (buf, 1, n, stage) != n) {
			fclose (stage);
			return -1;
		}
		left -= (uint32_t)n;
	}
	if (fflush (stage) != 0) {
		fclose (stage);
		return -1;
	}
	append->original = original;
	append->original_offset = offset;
	za->input->size = offset;
	za->fp = za->input->fp = stage;
	return 0;
}

#ifndef __wasi__
/* Open readers own a reference to the staged bytes. Give them a duplicate
 * descriptor so the writer's fclose can be checked before publishing. */
static int otezip_close_append_writer(zip_t *za) {
	FILE *writer = za->fp;
	FILE *reader = NULL;
	if (za->input->refs > 1) {
#ifdef _WIN32
		HANDLE process = GetCurrentProcess ();
		HANDLE handle;
		if (DuplicateHandle (process, (HANDLE)_get_osfhandle (_fileno (writer)),
				process, &handle, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
			reader = otezip_append_stream (handle, "rb");
		}
#else
#ifdef F_DUPFD_CLOEXEC
		int fd = fcntl (fileno (writer), F_DUPFD_CLOEXEC, 0);
#else
		int fd = dup (fileno (writer));
		if (fd >= 0 && fcntl (fd, F_SETFD, FD_CLOEXEC) != 0) {
			close (fd);
			fd = -1;
		}
#endif
		if (fd >= 0 && !(reader = fdopen (fd, "rb"))) {
			close (fd);
		}
#endif
		if (!reader) {
			return -1;
		}
	}
	za->fp = NULL;
	za->input->fp = reader;
	return fclose (writer);
}
#endif

/* Completes a new archive: close and check its writer before keeping it */
static int otezip_close_created(zip_t *za) {
#ifdef __wasi__
	return fflush (za->fp);
#else
	return otezip_close_append_writer (za);
#endif
}

static int otezip_publish_append(zip_t *za) {
	otezip_append *append = za->input->append;
	if (!otezip_append_unchanged (append) || !otezip_stage_matches (append)) {
		return -1;
	}
#ifdef _WIN32
	int fd = _fileno (za->fp);
	if (!otezip_win_same_security (append, (HANDLE)_get_osfhandle (fd)) ||
		_commit (fd) != 0 || otezip_close_append_writer (za) != 0) {
		return -1;
	}
	int closed = fclose (append->original);
	append->original = NULL;
	if (closed != 0 || !otezip_append_unchanged (append) || !otezip_stage_matches (append) ||
		!MoveFileExA (append->stage, append->path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		return -1;
	}
#elif defined(__wasi__)
	return -1;
#else
	int fd = fileno (za->fp);
	struct stat stage;
	if (fstat (fd, &stage) != 0 ||
		((stage.st_uid != append->stat.st_uid || stage.st_gid != append->stat.st_gid) &&
			fchown (fd, append->stat.st_uid, append->stat.st_gid) != 0) ||
		fchmod (fd, append->stat.st_mode & 0777) != 0 ||
		otezip_copy_append_metadata (fileno (append->original), fd, 0) != 0 || fsync (fd) != 0 ||
		otezip_close_append_writer (za) != 0 || !otezip_append_unchanged (append) || !otezip_stage_matches (append) ||
		rename (append->stage, append->path) != 0) {
		return -1;
	}
#endif
	free (append->stage);
	append->stage = NULL;
	return 0;
}
