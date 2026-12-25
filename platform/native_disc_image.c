#include "platform/native_disc_image.h"

#include <platform/native_path.h>
#if defined(_WIN32)
#include <platform/native_win32.h>
#endif

#include <SDL3/SDL_mutex.h>
#if defined(__vita__)
#include <psp2/io/fcntl.h>
#endif
#include <limits.h>
#if !defined(_WIN32)
#include <dirent.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NATIVE_DISC_IMAGE_PATH_MAX          1024
#define NATIVE_DISC_IMAGE_BIN_PATH          "ctr-u.bin"
#define NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE   2352u
#define NATIVE_DISC_IMAGE_FORM1_DATA_OFFSET 24u
#define NATIVE_DISC_IMAGE_FORM1_DATA_SIZE   2048u
#define NATIVE_DISC_IMAGE_MODE2_USER_OFFSET 16u
#define NATIVE_DISC_IMAGE_MODE2_USER_SIZE   2336u
#define NATIVE_DISC_IMAGE_PVD_LBA           16u
#define NATIVE_DISC_IMAGE_PVD_ROOT_RECORD   156u
#define NATIVE_DISC_IMAGE_DIRECTORY_FLAG    0x02u
#define NATIVE_DISC_IMAGE_READ_AHEAD_SECTORS 16u

// NOTE(aalhendi): This hardcodes only the common NTSC-U raw BIN layout:
// one MODE2/2352 data track at byte zero. The user still supplies all disc
// contents; native only uses this sector contract to read the image.

struct NativeDiscImageDirRecord
{
	u32 lba;
	u32 size;
	u8 flags;
	u8 nameLen;
	const u8 *name;
};

global_variable char s_nativeDiscImagePath[NATIVE_DISC_IMAGE_PATH_MAX];
global_variable char s_nativeDiscImageOverridePath[NATIVE_DISC_IMAGE_PATH_MAX];
#if defined(__vita__)
global_variable SceUID s_nativeDiscImageFd = -1;
#else
global_variable FILE *s_nativeDiscImageFile;
#endif
global_variable struct NativeDiscImageFile s_nativeDiscImageRoot;
global_variable int s_nativeDiscImageAvailable;
global_variable SDL_Mutex *s_nativeDiscImageMutex;
global_variable u32 s_nativeDiscImageSectorCount;
global_variable u32 s_nativeDiscImageCacheLba;
global_variable u32 s_nativeDiscImageCacheCount;
#if defined(__vita__)
global_variable u8 s_nativeDiscImageCache[NATIVE_DISC_IMAGE_READ_AHEAD_SECTORS * NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE]
    __attribute__((aligned(64)));
#else
global_variable u8 s_nativeDiscImageCache[NATIVE_DISC_IMAGE_READ_AHEAD_SECTORS * NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE];
#endif
internal int NativeDiscImage_FindHostImagePath(char *dst, size_t dstSize, NativeStr8 assetsDir)
{
#if defined(_WIN32)
	return NativePath_Join(dst, dstSize, assetsDir, NATIVE_STR8_LIT(NATIVE_DISC_IMAGE_BIN_PATH));
#else
	char dirPath[NATIVE_DISC_IMAGE_PATH_MAX];
	DIR *dir;
	struct dirent *entry;
	int found = 0;

	if (!NativePath_NormalizeSlashes(dirPath, sizeof(dirPath), assetsDir))
	{
		return 0;
	}

	dir = opendir(dirPath);
	if (dir == NULL)
	{
		return 0;
	}

	while ((entry = readdir(dir)) != NULL)
	{
		NativeStr8 entryName = NativeStr8_FromCString(entry->d_name);

		if (!NativeStr8_EqualsIgnoreCaseAscii(entryName, NATIVE_STR8_LIT(NATIVE_DISC_IMAGE_BIN_PATH)))
		{
			continue;
		}

		found = NativePath_Join(dst, dstSize, NativeStr8_FromCString(dirPath), entryName);
		break;
	}

	closedir(dir);
	return found;
#endif
}

internal u32 NativeDiscImage_ReadLE32(const u8 *data)
{
	return ((u32)data[0]) | ((u32)data[1] << 8) | ((u32)data[2] << 16) | ((u32)data[3] << 24);
}

internal int NativeDiscImage_CheckRawSectorHeader(const u8 *sector)
{
	u32 i;

	if ((sector[0] != 0x00) || (sector[11] != 0x00) || (sector[15] != 0x02))
	{
		return 0;
	}

	for (i = 1; i < 11; i++)
	{
		if (sector[i] != 0xff)
		{
			return 0;
		}
	}

	return 1;
}

internal int NativeDiscImage_FileIsOpen(void)
{
#if defined(__vita__)
	return s_nativeDiscImageFd >= 0;
#else
	return s_nativeDiscImageFile != NULL;
#endif
}

internal void NativeDiscImage_CloseFile(void)
{
#if defined(__vita__)
	if (s_nativeDiscImageFd >= 0)
	{
		sceIoClose(s_nativeDiscImageFd);
		s_nativeDiscImageFd = -1;
	}
#else
	if (s_nativeDiscImageFile != NULL)
	{
		fclose(s_nativeDiscImageFile);
		s_nativeDiscImageFile = NULL;
	}
#endif
}

#if !defined(__vita__)
internal FILE *NativeDiscImage_OpenHostFile(const char *path)
{
#if defined(_WIN32)
	// The path given on the command line is UTF-8, which fopen can't open on Windows.
	if (s_nativeDiscImageOverridePath[0] != '\0')
	{
		wchar_t widePath[NATIVE_DISC_IMAGE_PATH_MAX];

		if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, widePath, NATIVE_DISC_IMAGE_PATH_MAX) == 0)
		{
			return NULL;
		}
		return _wfopen(widePath, L"rb");
	}
#endif
	return fopen(path, "rb");
}

// Replaces the path of a .cue sheet with the .bin its first FILE line names.
internal int NativeDiscImage_ResolveCueSheet(char *path, size_t pathSize)
{
	NativeStr8 cuePath = NativeStr8_FromCString(path);
	char line[NATIVE_DISC_IMAGE_PATH_MAX];
	char cueDir[NATIVE_DISC_IMAGE_PATH_MAX];
	FILE *file;
	int found = 0;

	if ((cuePath.len < 4) || !NativeStr8_EqualsIgnoreCaseAscii(NativeStr8_Skip(cuePath, cuePath.len - 4u), NATIVE_STR8_LIT(".cue")))
	{
		return 1;
	}

	file = NativeDiscImage_OpenHostFile(path);
	if (file == NULL)
	{
		return 0;
	}

	while (!found && (fgets(line, sizeof(line), file) != NULL))
	{
		char *nameStart = strstr(line, "FILE \"");
		char *nameEnd;

		if (nameStart == NULL)
		{
			continue;
		}

		nameStart += 6;
		nameEnd = strchr(nameStart, '"');
		if (nameEnd == NULL)
		{
			break;
		}

		*nameEnd = '\0';
		if (!NativePath_Parent(cueDir, sizeof(cueDir), cuePath))
		{
			strcpy(cueDir, ".");
		}
		found = NativePath_Join(path, pathSize, NativeStr8_FromCString(cueDir), NativeStr8_FromCString(nameStart));
	}

	fclose(file);
	return found;
}
#endif

internal int NativeDiscImage_OpenFile(const char *path, u64 *sizeOut)
{
#if defined(__vita__)
	SceOff imageSize;

	s_nativeDiscImageFd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (s_nativeDiscImageFd < 0)
	{
		return 0;
	}
	imageSize = sceIoLseek(s_nativeDiscImageFd, 0, SCE_SEEK_END);
	if (imageSize <= 0)
	{
		NativeDiscImage_CloseFile();
		return 0;
	}
	*sizeOut = (u64)imageSize;
	return 1;
#else
	long imageSize;

	s_nativeDiscImageFile = NativeDiscImage_OpenHostFile(path);
	if (s_nativeDiscImageFile == NULL)
	{
		return 0;
	}
	if ((fseek(s_nativeDiscImageFile, 0, SEEK_END) != 0) || ((imageSize = ftell(s_nativeDiscImageFile)) <= 0) ||
	    (fseek(s_nativeDiscImageFile, 0, SEEK_SET) != 0))
	{
		NativeDiscImage_CloseFile();
		return 0;
	}
	*sizeOut = (u64)imageSize;
	return 1;
#endif
}

internal int NativeDiscImage_ReadFileAt(void *dst, u32 byteCount, u64 offset)
{
#if defined(__vita__)
	return (offset <= (u64)INT64_MAX) &&
	       (sceIoPread(s_nativeDiscImageFd, dst, (SceSize)byteCount, (SceOff)offset) == (int)byteCount);
#else
	return (offset <= (u64)LONG_MAX) && (fseek(s_nativeDiscImageFile, (long)offset, SEEK_SET) == 0) &&
	       (fread(dst, 1, byteCount, s_nativeDiscImageFile) == byteCount);
#endif
}

// Caller owns s_nativeDiscImageMutex.
internal int NativeDiscImage_EnsureRawSectorCached(u32 lba)
{
	u64 offset;
	u32 readCount;

	if (!NativeDiscImage_FileIsOpen())
	{
		return 0;
	}

	if ((lba < s_nativeDiscImageCacheLba) || (lba >= s_nativeDiscImageCacheLba + s_nativeDiscImageCacheCount))
	{
		int refillOk;
		u32 cacheLba;

		if (lba >= s_nativeDiscImageSectorCount)
		{
			return 0;
		}

		cacheLba = lba & ~(NATIVE_DISC_IMAGE_READ_AHEAD_SECTORS - 1u);
		readCount = s_nativeDiscImageSectorCount - cacheLba;
		if (readCount > NATIVE_DISC_IMAGE_READ_AHEAD_SECTORS)
		{
			readCount = NATIVE_DISC_IMAGE_READ_AHEAD_SECTORS;
		}

		offset = (u64)cacheLba * NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE;
		refillOk = NativeDiscImage_ReadFileAt(s_nativeDiscImageCache, readCount * NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE, offset);
		if (!refillOk)
		{
			s_nativeDiscImageCacheCount = 0;
			return 0;
		}

		s_nativeDiscImageCacheLba = cacheLba;
		s_nativeDiscImageCacheCount = readCount;
	}
	return 1;
}
internal int NativeDiscImage_ReadRawSector(u32 lba, u8 *sector)
{
	u32 cacheIndex;
	int result = 0;

	if (!NativeDiscImage_FileIsOpen() || (sector == NULL))
	{
		return 0;
	}

	if (s_nativeDiscImageMutex != NULL)
	{
		SDL_LockMutex(s_nativeDiscImageMutex);
	}
	if (!NativeDiscImage_EnsureRawSectorCached(lba))
	{
		goto done;
	}

	cacheIndex = lba - s_nativeDiscImageCacheLba;
	memcpy(sector, &s_nativeDiscImageCache[cacheIndex * NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE], NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE);

	result = NativeDiscImage_CheckRawSectorHeader(sector);

done:
	if (s_nativeDiscImageMutex != NULL)
	{
		SDL_UnlockMutex(s_nativeDiscImageMutex);
	}
	return result;
}

internal int NativeDiscImage_ReadSectorPayloads(u32 lba, u32 sectorCount, u32 payloadOffset, u32 payloadSize, void *dst)
{
	u8 *out = (u8 *)dst;

	while (sectorCount != 0)
	{
		u32 cacheIndex;
		u32 copyCount;
		u32 i;
		int result = 1;

		if (s_nativeDiscImageMutex != NULL)
		{
			SDL_LockMutex(s_nativeDiscImageMutex);
		}
		if (!NativeDiscImage_EnsureRawSectorCached(lba))
		{
			result = 0;
			goto batchDone;
		}

		cacheIndex = lba - s_nativeDiscImageCacheLba;
		copyCount = s_nativeDiscImageCacheCount - cacheIndex;
		if (copyCount > sectorCount)
		{
			copyCount = sectorCount;
		}

		for (i = 0; i < copyCount; i++)
		{
			const u8 *rawSector = &s_nativeDiscImageCache[(cacheIndex + i) * NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE];

			if (!NativeDiscImage_CheckRawSectorHeader(rawSector))
			{
				result = 0;
				break;
			}
			memcpy(&out[(size_t)i * payloadSize], &rawSector[payloadOffset], payloadSize);
		}

	batchDone:
		if (s_nativeDiscImageMutex != NULL)
		{
			SDL_UnlockMutex(s_nativeDiscImageMutex);
		}
		if (!result)
		{
			return 0;
		}

		lba += copyCount;
		sectorCount -= copyCount;
		out += (size_t)copyCount * payloadSize;
	}

	return 1;
}

internal int NativeDiscImage_ReadDataSector(u32 lba, u8 *payload)
{
	u8 sector[NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE];

	if (!NativeDiscImage_ReadRawSector(lba, sector))
	{
		return 0;
	}

	memcpy(payload, &sector[NATIVE_DISC_IMAGE_FORM1_DATA_OFFSET], NATIVE_DISC_IMAGE_FORM1_DATA_SIZE);
	return 1;
}

internal int NativeDiscImage_ParseDirRecord(const u8 *src, size_t available, struct NativeDiscImageDirRecord *record)
{
	u8 length;

	if ((src == NULL) || (record == NULL) || (available < 34))
	{
		return 0;
	}

	length = src[0];
	if ((length == 0) || (length > available) || (length < 34))
	{
		return 0;
	}

	record->lba = NativeDiscImage_ReadLE32(&src[2]);
	record->size = NativeDiscImage_ReadLE32(&src[10]);
	record->flags = src[25];
	record->nameLen = src[32];
	record->name = &src[33];

	if ((u32)record->nameLen + 33u > length)
	{
		return 0;
	}

	return 1;
}

internal int NativeDiscImage_NameEquals(const struct NativeDiscImageDirRecord *record, NativeStr8 component)
{
	size_t recordLen;
	size_t componentLen;
	size_t i;

	if ((record == NULL) || (record->name == NULL) || (component.ptr == NULL))
	{
		return 0;
	}

	recordLen = record->nameLen;
	componentLen = component.len;

	while ((recordLen > 0) && (record->name[recordLen - 1u] == ' '))
	{
		recordLen--;
	}

	if ((recordLen > 2) && (record->name[recordLen - 2u] == ';') && (record->name[recordLen - 1u] == '1'))
	{
		recordLen -= 2;
	}

	if ((componentLen > 2) && (component.ptr[componentLen - 2u] == ';') && (component.ptr[componentLen - 1u] == '1'))
	{
		componentLen -= 2;
	}

	if (recordLen != componentLen)
	{
		return 0;
	}

	for (i = 0; i < componentLen; i++)
	{
		if (NativeStr8_ToUpperAscii(record->name[i]) != NativeStr8_ToUpperAscii(component.ptr[i]))
		{
			return 0;
		}
	}

	return 1;
}

internal NativeStr8 NativeDiscImage_NextPathComponent(NativeStr8 *path)
{
	NativeStr8 result = *path;
	size_t i;

	while ((result.len != 0) && NativePath_IsSeparator(result.ptr[0]))
	{
		result = NativeStr8_Skip(result, 1);
	}

	for (i = 0; i < result.len; i++)
	{
		if (NativePath_IsSeparator(result.ptr[i]))
		{
			NativeStr8 component = {result.ptr, i};
			*path = NativeStr8_Skip(result, i + 1u);
			return component;
		}
	}

	*path = NativeStr8_Skip(result, result.len);
	return result;
}

internal u32 NativeDiscImage_DataSectorCount(u32 size)
{
	return (size + (NATIVE_DISC_IMAGE_FORM1_DATA_SIZE - 1u)) / NATIVE_DISC_IMAGE_FORM1_DATA_SIZE;
}

internal u32 NativeDiscImage_RawSectorCount(u32 size)
{
	if ((size != 0) && ((size % NATIVE_DISC_IMAGE_MODE2_USER_SIZE) == 0))
	{
		return size / NATIVE_DISC_IMAGE_MODE2_USER_SIZE;
	}

	return NativeDiscImage_DataSectorCount(size);
}

internal int NativeDiscImage_ReadDirectoryBytes(const struct NativeDiscImageFile *dir, u8 **dataOut, int *sizeOut)
{
	u32 sectorCount;
	u8 *data;
	u32 sector;

	*dataOut = NULL;
	*sizeOut = 0;

	if ((dir == NULL) || (dir->size == 0) || (dir->size > 0x7fffffff))
	{
		return 0;
	}

	sectorCount = NativeDiscImage_DataSectorCount(dir->size);
	if (sectorCount == 0)
	{
		return 0;
	}

	data = (u8 *)malloc((size_t)sectorCount * NATIVE_DISC_IMAGE_FORM1_DATA_SIZE);
	if (data == NULL)
	{
		return 0;
	}

	for (sector = 0; sector < sectorCount; sector++)
	{
		if (!NativeDiscImage_ReadDataSector(dir->lba + sector, &data[sector * NATIVE_DISC_IMAGE_FORM1_DATA_SIZE]))
		{
			free(data);
			return 0;
		}
	}

	*dataOut = data;
	*sizeOut = (int)dir->size;
	return 1;
}

internal int NativeDiscImage_FindInDirectory(const struct NativeDiscImageFile *dir, NativeStr8 component, struct NativeDiscImageFile *fileOut, u8 *flagsOut)
{
	u8 *data;
	int size;
	int offset;
	int found = 0;

	if (!NativeDiscImage_ReadDirectoryBytes(dir, &data, &size))
	{
		return 0;
	}

	offset = 0;
	while (offset < size)
	{
		struct NativeDiscImageDirRecord record;
		u8 length = data[offset];

		if (length == 0)
		{
			offset = (offset + (int)NATIVE_DISC_IMAGE_FORM1_DATA_SIZE) & ~((int)NATIVE_DISC_IMAGE_FORM1_DATA_SIZE - 1);
			continue;
		}

		if ((length < 34) || (offset + length > size))
		{
			break;
		}

		if (NativeDiscImage_ParseDirRecord(&data[offset], (size_t)(size - offset), &record) && NativeDiscImage_NameEquals(&record, component))
		{
			fileOut->lba = record.lba;
			fileOut->size = record.size;
			*flagsOut = record.flags;
			found = 1;
			break;
		}

		offset += length;
	}

	free(data);
	return found;
}

internal int NativeDiscImage_LoadRoot(void)
{
	u8 sector[NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE];
	struct NativeDiscImageDirRecord root;

	if (!NativeDiscImage_ReadRawSector(NATIVE_DISC_IMAGE_PVD_LBA, sector))
	{
		return 0;
	}

	if ((memcmp(&sector[NATIVE_DISC_IMAGE_FORM1_DATA_OFFSET + 1], "CD001", 5) != 0) || (sector[NATIVE_DISC_IMAGE_FORM1_DATA_OFFSET] != 1) ||
	    (sector[NATIVE_DISC_IMAGE_FORM1_DATA_OFFSET + 6] != 1))
	{
		return 0;
	}

	if (!NativeDiscImage_ParseDirRecord(&sector[NATIVE_DISC_IMAGE_FORM1_DATA_OFFSET + NATIVE_DISC_IMAGE_PVD_ROOT_RECORD],
	                                    NATIVE_DISC_IMAGE_FORM1_DATA_SIZE - NATIVE_DISC_IMAGE_PVD_ROOT_RECORD, &root))
	{
		return 0;
	}

	s_nativeDiscImageRoot.lba = root.lba;
	s_nativeDiscImageRoot.size = root.size;
	return 1;
}

int NativeDiscImage_SetImagePath(const char *path)
{
	return NativePath_NormalizeSlashes(s_nativeDiscImageOverridePath, sizeof(s_nativeDiscImageOverridePath), NativeStr8_FromCString(path));
}

int NativeDiscImage_HasImagePath(void)
{
	return s_nativeDiscImageOverridePath[0] != '\0';
}

int NativeDiscImage_IsAvailable(void)
{
	return s_nativeDiscImageAvailable;
}

int NativeDiscImage_Init(const char *assetsDir)
{
	char path[NATIVE_DISC_IMAGE_PATH_MAX];
	u64 imageSize;
	if (s_nativeDiscImageMutex == NULL)
	{
		s_nativeDiscImageMutex = SDL_CreateMutex();
	}

	s_nativeDiscImageAvailable = 0;
	s_nativeDiscImagePath[0] = '\0';
	s_nativeDiscImageSectorCount = 0;
	s_nativeDiscImageCacheLba = 0;
	s_nativeDiscImageCacheCount = 0;

	NativeDiscImage_CloseFile();

#if !defined(__vita__)
	if (NativeDiscImage_HasImagePath())
	{
		strcpy(path, s_nativeDiscImageOverridePath);
		if (!NativeDiscImage_ResolveCueSheet(path, sizeof(path)))
		{
			return 0;
		}
	}
	else
#endif
	if ((assetsDir == NULL) || !NativeDiscImage_FindHostImagePath(path, sizeof(path), NativeStr8_FromCString(assetsDir)))
	{
		return 0;
	}

	if (!NativeDiscImage_OpenFile(path, &imageSize))
	{
		return 0;
	}
	if ((imageSize % NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE) != 0)
	{
		NativeDiscImage_CloseFile();
		return 0;
	}
	s_nativeDiscImageSectorCount = (u32)(imageSize / NATIVE_DISC_IMAGE_RAW_SECTOR_SIZE);

	if (!NativeDiscImage_LoadRoot())
	{
		NativeDiscImage_CloseFile();
		return 0;
	}

	if (!NativePath_NormalizeSlashes(s_nativeDiscImagePath, sizeof(s_nativeDiscImagePath), NativeStr8_FromCString(path)))
	{
		NativeDiscImage_CloseFile();
		return 0;
	}

	s_nativeDiscImageAvailable = 1;
	return 1;
}

int NativeDiscImage_FindFile(const char *path, struct NativeDiscImageFile *fileOut)
{
	NativeStr8 remaining = NativePath_SkipLeadingSeparators(NativeStr8_FromCString(path));
	struct NativeDiscImageFile current = s_nativeDiscImageRoot;
	u8 flags = NATIVE_DISC_IMAGE_DIRECTORY_FLAG;

	if (!s_nativeDiscImageAvailable || (path == NULL) || (fileOut == NULL))
	{
		return 0;
	}

	while (remaining.len != 0)
	{
		NativeStr8 component = NativeDiscImage_NextPathComponent(&remaining);

		if (component.len == 0)
		{
			continue;
		}

		if ((flags & NATIVE_DISC_IMAGE_DIRECTORY_FLAG) == 0)
		{
			return 0;
		}

		if (!NativeDiscImage_FindInDirectory(&current, component, &current, &flags))
		{
			return 0;
		}
	}

	if ((flags & NATIVE_DISC_IMAGE_DIRECTORY_FLAG) != 0)
	{
		return 0;
	}

	*fileOut = current;
	return 1;
}

internal int NativeDiscImage_ReadDataBytes(const struct NativeDiscImageFile *file, u32 offset, void *dst, size_t size)
{
	u8 sector[NATIVE_DISC_IMAGE_FORM1_DATA_SIZE];
	u8 *out = (u8 *)dst;

	if ((file == NULL) || (dst == NULL) || ((u64)offset + size > file->size))
	{
		return 0;
	}

	while (size != 0)
	{
		u32 sectorIndex = offset / NATIVE_DISC_IMAGE_FORM1_DATA_SIZE;
		u32 sectorOffset = offset % NATIVE_DISC_IMAGE_FORM1_DATA_SIZE;
		size_t copySize = NATIVE_DISC_IMAGE_FORM1_DATA_SIZE - sectorOffset;

		if (copySize > size)
		{
			copySize = size;
		}

		if (!NativeDiscImage_ReadDataSector(file->lba + sectorIndex, sector))
		{
			return 0;
		}

		memcpy(out, &sector[sectorOffset], copySize);
		out += copySize;
		offset += (u32)copySize;
		size -= copySize;
	}

	return 1;
}

int NativeDiscImage_ReadDataSectors(const struct NativeDiscImageFile *file, u32 sector, u32 sectorCount, void *dst)
{
	u32 fileSectorCount;

	if ((file == NULL) || (dst == NULL))
	{
		return 0;
	}

	fileSectorCount = NativeDiscImage_DataSectorCount(file->size);
	if ((sector > fileSectorCount) || (sectorCount > fileSectorCount - sector))
	{
		return 0;
	}

	return NativeDiscImage_ReadSectorPayloads(file->lba + sector, sectorCount, NATIVE_DISC_IMAGE_FORM1_DATA_OFFSET,
	                                          NATIVE_DISC_IMAGE_FORM1_DATA_SIZE, dst);
}

int NativeDiscImage_ReadRawSectors(const struct NativeDiscImageFile *file, u32 sector, u32 sectorCount, void *dst)
{
	u32 fileSectorCount;

	if ((file == NULL) || (dst == NULL))
	{
		return 0;
	}

	fileSectorCount = NativeDiscImage_RawSectorCount(file->size);
	if ((sector > fileSectorCount) || (sectorCount > fileSectorCount - sector))
	{
		return 0;
	}

	return NativeDiscImage_ReadSectorPayloads(file->lba + sector, sectorCount, NATIVE_DISC_IMAGE_MODE2_USER_OFFSET,
	                                          NATIVE_DISC_IMAGE_MODE2_USER_SIZE, dst);
}

int NativeDiscImage_ReadFileBytes(const char *path, int rawSectors, u8 **dataOut, int *sizeOut)
{
	struct NativeDiscImageFile file;
	u32 sectorCount;
	u32 size;
	u8 *data;

	*dataOut = NULL;
	*sizeOut = 0;

	if (!NativeDiscImage_FindFile(path, &file))
	{
		return 0;
	}

	if (rawSectors)
	{
		sectorCount = NativeDiscImage_RawSectorCount(file.size);
		size = sectorCount * NATIVE_DISC_IMAGE_MODE2_USER_SIZE;
	}
	else
	{
		sectorCount = NativeDiscImage_DataSectorCount(file.size);
		size = file.size;
	}

	if ((sectorCount == 0) || (size > 0x7fffffffu))
	{
		return 0;
	}

	data = (u8 *)malloc((size_t)size);
	if (data == NULL)
	{
		return 0;
	}

	if (rawSectors)
	{
		if (!NativeDiscImage_ReadRawSectors(&file, 0, sectorCount, data))
		{
			free(data);
			return 0;
		}
	}
	else if (!NativeDiscImage_ReadDataBytes(&file, 0, data, size))
	{
		free(data);
		return 0;
	}

	*dataOut = data;
	*sizeOut = (int)size;
	return 1;
}
