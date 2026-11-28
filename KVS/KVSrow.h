//
// Created by David Ding on 3/28/25.
//

#ifndef KVSROW_H
#define KVSROW_H

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>
#include <iostream>
#include <sstream>

namespace KVS {

    struct Cell {
		std::vector<uint8_t> value;
		uint64_t version;

		Cell() : version(0) {}
		Cell(std::vector<uint8_t> value) : value(value), version(0) {}
    };

    class Row {
		private:
			std::string key;
			std::map<std::string, Cell> cell_map;
			std::vector<std::string> columns;

			std::mutex row_lock;

		public:
			Row(const std::string& row_key) : key(row_key) {}

			std::string getKey() const {
				return key;
			}

			std::map<std::string, Cell> getCellMap() const {
				return cell_map;
			}

			void put(const std::string& row_key, Cell& cell) {
				std::lock_guard<std::mutex> lock(row_lock);
				cell_map[row_key] = cell;
				cell.version++;
			}

			std::shared_ptr<Cell> get(const std::string& row_key) {
				std::lock_guard<std::mutex> lock(row_lock);
				auto it = cell_map.find(row_key);
				if (it != cell_map.end()) {
					return std::make_shared<Cell>(it->second);
				}
				return nullptr;
			}

			bool del(const std::string& col_key) {
				std::lock_guard<std::mutex> lock(row_lock);
				auto it = cell_map.find(col_key);
				if (it == cell_map.end()) {
					return false;
				}
				cell_map.erase(it);
				return true;
			}

			bool hasColumn(const std::string& col_key) const {
				return cell_map.find(col_key) != cell_map.end();
			}

			void doCheckPoint(std::ostream& snap) {
				std::lock_guard<std::mutex> lock(row_lock);

				// Add a magic number to identify the checkpoint format
				const uint32_t magic = 0x524F5744; // "ROWD"
				snap.write(reinterpret_cast<const char*>(&magic), sizeof(magic));

				uint32_t cell_count = cell_map.size();
				snap.write(reinterpret_cast<const char*>(&cell_count), sizeof(cell_count));

				for (const auto& cell_pair : cell_map) {
					const std::string& col_key = cell_pair.first;
					const Cell& cell = cell_pair.second;

					// Write column key length and key
					uint32_t col_key_len = col_key.length();
					snap.write(reinterpret_cast<const char*>(&col_key_len), sizeof(col_key_len));
					snap.write(col_key.c_str(), col_key_len);

					// Write version number
					snap.write(reinterpret_cast<const char*>(&cell.version), sizeof(cell.version));

					// Write value length and value
					uint32_t val_len = cell.value.size();
					snap.write(reinterpret_cast<const char*>(&val_len), sizeof(val_len));

					if (val_len > 0) {
						snap.write(reinterpret_cast<const char*>(cell.value.data()), val_len);
					}
				}
			}

			void loadFromCheckPoint(std::istream& snap) {
				std::lock_guard<std::mutex> lock(row_lock);

				// Read the magic number to identify the checkpoint format
				uint32_t magic;
				snap.read(reinterpret_cast<char*>(&magic), sizeof(magic));

				if (magic != 0x524F5744) {
					throw std::runtime_error("Invalid row magic number in checkpoint");
				}

				cell_map.clear();

				// Read the number of cells
				uint32_t cell_count;
				snap.read(reinterpret_cast<char*>(&cell_count), sizeof(cell_count));

				for (uint32_t i = 0; i < cell_count; i++) {
					// Read column key length
					uint32_t col_key_len;
					snap.read(reinterpret_cast<char*>(&col_key_len), sizeof(col_key_len));

					if (col_key_len > 10000) { // Additional reasonable check (10KB)
						throw std::runtime_error("Invalid column key length");
					}

					// Read column key
					std::string col_key(col_key_len, '\0');
					snap.read(&col_key[0], col_key_len);

					// Read version number
					uint64_t version;
					snap.read(reinterpret_cast<char*>(&version), sizeof(version));

					// Read value length
					uint32_t val_len;
					snap.read(reinterpret_cast<char*>(&val_len), sizeof(val_len));

					if (val_len > 100 * 1024 * 1024) { // reasonable check (100MB)
						throw std::runtime_error("Invalid value length");
					}

					// Read value
					std::vector<uint8_t> val_data(val_len);
					if (val_len > 0) {
						snap.read(reinterpret_cast<char*>(val_data.data()), val_len);
					}

					// Create a new Cell object and add it to the cell_map
					Cell cell(val_data);
					cell.version = version;
					cell_map[col_key] = cell;
				}
			}
    };
}

#endif //KVSROW_H