/* Stage changes to existing ZIPs beside the original and publish on close. */

typedef struct otezip_append {
	FILE *original;
	char *path;
	char *stage;
	uint32_t original_offset;
#ifdef _WIN32
	BY_HANDLE_FILE_INFORMATION stat;
	HANDLE lock;
#else
	struct stat stat;
#endif
} otezip_append;

#ifdef _WIN32
static FILE *otezip_append_stream(HANDLE handle, const char *mode) {
	if (handle == INVALID_HANDLE_VALUE) {
		return NULL;
	}
	int fd = _open_osfhandle ((intptr_t)handle, _O_BINARY | _O_RDWR);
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
#else
static FILE *otezip_open_append(const char *path) {
	return fopen (path, "r+b");
}
#endif

static FILE *otezip_open_new_zip(const char *path) {
#ifdef _WIN32
	return otezip_append_stream (CreateFileA (path, GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL), "w+b");
#else
	int fd = open (path, O_RDWR | O_CREAT | O_EXCL, 0666);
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

static void otezip_append_free(otezip_append *append) {
	if (!append) {
		return;
	}
	otezip_append_unlock (append);
	if (append->stage) {
		unlink (append->stage);
	}
	free (append->stage);
	free (append->path);
	free (append);
}

static int otezip_append_snapshot(otezip_input *input, const char *path) {
	otezip_append *append = calloc (1, sizeof (*append));
	if (!append) {
		return -1;
	}
	input->append = append;
#ifdef _WIN32
	(void)path;
	HANDLE original = (HANDLE)_get_osfhandle (_fileno (input->fp));
	if (!GetFileInformationByHandle (original, &append->stat) ||
		GetFileType (original) != FILE_TYPE_DISK ||
		(append->stat.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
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
	DWORD size = GetFinalPathNameByHandleA (original, NULL, 0, FILE_NAME_NORMALIZED);
	if (size) {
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
	if (fstat (fd, &append->stat) != 0 || !S_ISREG (append->stat.st_mode)) {
		return -1;
	}
	append->path = realpath (path, NULL);
#endif
	return append->path? 0: -1;
}

static int otezip_append_unchanged(const otezip_append *append) {
#ifdef _WIN32
	HANDLE handle = CreateFileA (append->path, FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	if (handle == INVALID_HANDLE_VALUE) {
		return 0;
	}
	BY_HANDLE_FILE_INFORMATION now;
	int ok = GetFileInformationByHandle (handle, &now);
	CloseHandle (handle);
	const BY_HANDLE_FILE_INFORMATION *old = &append->stat;
	return ok && now.dwVolumeSerialNumber == old->dwVolumeSerialNumber &&
		now.nFileIndexLow == old->nFileIndexLow && now.nFileIndexHigh == old->nFileIndexHigh &&
		now.nFileSizeLow == old->nFileSizeLow && now.nFileSizeHigh == old->nFileSizeHigh &&
		CompareFileTime (&now.ftLastWriteTime, &old->ftLastWriteTime) == 0;
#else
	struct stat now;
	const struct stat *old = &append->stat;
	if (lstat (append->path, &now) != 0 || now.st_dev != old->st_dev ||
		now.st_ino != old->st_ino || now.st_size != old->st_size ||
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
		HANDLE handle = CreateFileA (stage, GENERIC_READ | GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
		if (handle != INVALID_HANDLE_VALUE) {
			fp = otezip_append_stream (handle, "w+b");
			if (!fp) {
				unlink (stage);
			}
		}
	}
#else
	int fd = mkstemp (stage);
	if (fd >= 0) {
		fp = fdopen (fd, "w+b");
		if (!fp) {
			close (fd);
			unlink (stage);
		}
	}
#endif
	if (!fp) {
		free (stage);
		return NULL;
	}
	append->stage = stage;
	return fp;
}

static int otezip_stage_append(zip_t *za, uint32_t offset) {
	otezip_append *append = za->input->append;
	if (!otezip_append_unchanged (append)) {
		return -1;
	}
	FILE *stage = otezip_append_temp (append);
	if (!stage) {
		return -1;
	}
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

/* Open readers own a reference to the staged bytes. Give them a duplicate
 * descriptor so the writer's fclose can be checked before publishing. */
static int otezip_close_append_writer(zip_t *za) {
	FILE *writer = za->fp;
	FILE *reader = NULL;
	if (za->input->refs > 1) {
#ifdef _WIN32
		int fd = _dup (_fileno (writer));
		if (fd >= 0 && !(reader = _fdopen (fd, "rb"))) {
			_close (fd);
		}
#else
		int fd = dup (fileno (writer));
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

static int otezip_publish_append(zip_t *za) {
	otezip_append *append = za->input->append;
	if (!otezip_append_unchanged (append)) {
		return -1;
	}
#ifdef _WIN32
	if (_commit (_fileno (za->fp)) != 0 || otezip_close_append_writer (za) != 0) {
		return -1;
	}
	int closed = fclose (append->original);
	append->original = NULL;
	if (closed != 0 || !otezip_append_unchanged (append) ||
		!MoveFileExA (append->stage, append->path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		return -1;
	}
#else
	int fd = fileno (za->fp);
	struct stat stage;
	if (fstat (fd, &stage) != 0 ||
		((stage.st_uid != append->stat.st_uid || stage.st_gid != append->stat.st_gid) &&
			fchown (fd, append->stat.st_uid, append->stat.st_gid) != 0) ||
		fchmod (fd, append->stat.st_mode & 0777) != 0 || fsync (fd) != 0 ||
		otezip_close_append_writer (za) != 0 || !otezip_append_unchanged (append) ||
		rename (append->stage, append->path) != 0) {
		return -1;
	}
#endif
	free (append->stage);
	append->stage = NULL;
	return 0;
}
