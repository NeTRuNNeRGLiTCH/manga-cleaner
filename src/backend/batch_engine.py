import os
import unicodedata
from src.utils.config import Config
from src.utils.image_io import write_rgb_image
from src.utils.paths import Paths
from src.utils.logger import logger

#/////////////////////////////////#
#    BATCH PROCESSING CONTROLLER  #
#/////////////////////////////////#

class BatchEngine:
    def __init__(self):
        self.files = []
        self.current_index = 0
        self.output_dir = ""
        self.export_format = "jpg"

    def initialize_batch(self, file_paths, export_format):
        self.files = file_paths
        self.export_format = (export_format or "").strip().lower()
        self.current_index = 0

        if self.export_format and self.export_format != "none":
            stems = [unicodedata.normalize("NFC", os.path.splitext(os.path.basename(p))[0]).casefold()
                     for p in self.files]
            if len(stems) != len(set(stems)):
                raise OSError("Batch pages have duplicate filenames without extensions.")
            # Never overwrite a previous batch after the counter wraps or is reset.
            for _ in range(65535):
                batch_id = Config.get_next_batch_id()
                self.output_dir = os.path.join(Paths.PROCESSED, batch_id)
                try:
                    os.makedirs(self.output_dir, exist_ok=False)
                    break
                except FileExistsError:
                    continue
            else:
                raise OSError("No unused batch directory is available.")
        else:
            self.output_dir = ""
            
        logger.info(f"Batch Engine Ready: {self.output_dir or 'memory only (no export)'}")
        return self.output_dir

    def get_next(self):
        if self.current_index < len(self.files):
            path = self.files[self.current_index]
            return path
        return None

    def save_current(self, cv_img):
        if not self.export_format or self.export_format == "none":
            logger.info("[+] Page processed and kept in session memory.")
            self.current_index += 1
            return self.current_index >= len(self.files)

        ext = self.export_format if self.export_format not in ["photoshop", "photopea"] else "png"
        orig_name = os.path.splitext(os.path.basename(self.files[self.current_index]))[0]
        filename = f"{orig_name}_cleaned.{ext}"
        save_path = os.path.join(self.output_dir, filename)
        
        write_rgb_image(save_path, cv_img)
        
        logger.info(f"[+] Successfully Saved Cleaned: {filename}")
        self.current_index += 1
        return self.current_index >= len(self.files)
