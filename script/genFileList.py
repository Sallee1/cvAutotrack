# LEGACY: 热更新资源发布已统一到
# cvAutoTrack.CacheGenerator.v3/tools/build_release.py。
# 该脚本保留仅作参考；新流程会在生成 dependents.json 的同时完成资源转换与版本管理。
import os
import hashlib
import json
import shutil

# Directory to process
url = "https://cvat-ota.cocogoat.cn/download/cvautotrack/cvat_rc_beta_v1"
directory = "../cvat_rc_beta_v1"
output_file = os.path.join(directory, "dependents.json")
output_md5_file = os.path.join(directory, "dependents.json.md5")

# Function to calculate MD5 hash of a file
def calculate_md5(filepath):
    hash_md5 = hashlib.md5()
    with open(filepath, "rb") as f:
        for chunk in iter(lambda: f.read(4096), b""):
            hash_md5.update(chunk)
    return hash_md5.hexdigest().upper()

# Function to calculate sumMD5
def calculate_sum_md5(file_hashes):
    sum_md5 = 0
    for file_hash in file_hashes:
        sum_md5 ^= int(file_hash, 16)
    return f"{sum_md5:032X}"

# Function to increment version number
def increment_version(version):
    major, minor, patch = map(int, version.split('.'))
    patch += 1
    return f"{major}.{minor}.{patch}"

# Main logic
def main():
    filelist = []
    file_hashes = []
    existing_files = set()
    current_files = set()

    # Traverse the directory
    for root, _, files in os.walk(directory):
        for file in files:
            if file == "dependents.json" or file == "dependents.json.md5":
                continue

            filepath = os.path.join(root, file)
            relative_path = os.path.relpath(filepath, directory)
            relative_path = relative_path.replace('\\', '/')
            current_files.add(relative_path)

            file_md5 = calculate_md5(filepath)
            file_hashes.append(file_md5)

            filelist.append({
                "filename": relative_path,
                "url": f"{url}/{relative_path}",
                "md5": file_md5
            })

    # Calculate sumMD5
    sum_md5 = calculate_sum_md5(file_hashes)

    # Check if dependents.json exists
    if os.path.exists(output_file):
        with open(output_file, "r") as f:
            data = json.load(f)

        existing_files = {item["filename"] for item in data.get("filelist", [])}

        if data.get("sumMD5") != sum_md5:
            data["version"] = increment_version(data["version"])
            data["sumMD5"] = sum_md5
            data["filelist"] = filelist

            with open(output_file, "w") as f:
                json.dump(data, f, indent=4)
    else:
        # Create a new dependents.json
        data = {
            "version": "1.0.0",
            "sumMD5": sum_md5,
            "filelist": filelist
        }

        with open(output_file, "w") as f:
            json.dump(data, f, indent=4)
    # save dependents.json.md5
    dep_md5 = calculate_md5(output_file)
    
    with open(output_md5_file,mode = "w") as f:
        f.write(dep_md5)

if __name__ == "__main__":
    main()