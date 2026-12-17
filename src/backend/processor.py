import cv2
import numpy as np
from src.backend.ai_manager import AIManager
from src.utils.logger import logger

#/////////////////////////////////#
#    DYNAMIC ROI CLEANING ENGINE  #
#/////////////////////////////////#

class ImageProcessor:
    @staticmethod
    def run_ocr_logic(cv_img, language="ENG"):
        engine = AIManager.get_ocr()
        if not engine: return np.zeros(cv_img.shape[:2], dtype=np.uint8)

        # Strip alpha channel just for AI Inference
        if len(cv_img.shape) == 3 and cv_img.shape[2] == 4:
            cv_img_rgb = cv_img[:, :, :3]
        else:
            cv_img_rgb = cv_img

        h, w = cv_img_rgb.shape[:2]
        ph, pw = ((h + 31) // 32 * 32), ((w + 31) // 32 * 32)
        pad_h, pad_w = ph - h, pw - w
        
        padded = cv2.copyMakeBorder(cv_img_rgb, 0, pad_h, 0, pad_w, cv2.BORDER_CONSTANT, value=[0,0,0])
        img_data = padded.astype(np.float32) / 255.0
        img_data = np.transpose(img_data, (2, 0, 1))[np.newaxis, :]

        outputs = engine.run(img_data)
        heatmap = outputs[0][0][0]
        heatmap = heatmap[0:h, 0:w]
        
        mask = (heatmap > 0.3).astype(np.uint8) * 255
        
        #/////////////////////////////////#
        #     4% DYNAMIC MASK DILATION    #
        #/////////////////////////////////#
        k_size = max(11, int(w * 0.04)) 
        if k_size % 2 == 0: k_size += 1
        
        kernel = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (k_size, k_size))
        mask = cv2.dilate(mask, kernel, iterations=2)
        
        logger.info(f"[+] OCR Mask Ready: {k_size}px (3% expansion)")
        return mask

    @staticmethod
    def run_clean_logic(cv_img, mask_img, max_tile_size, progress_callback=None):
        engine = AIManager.get_lama()
        if not engine: return cv_img, []

        h, w = cv_img.shape[:2]
        output = cv_img.copy()
        history = []

        if max_tile_size <= 0:
            raise ValueError("Tile size must be positive.")
        mask_img = (mask_img > 127).astype(np.uint8) * 255
        _, labels, stats, _ = cv2.connectedComponentsWithStats(mask_img, connectivity=8)
        blobs = [(i, stats[i]) for i in range(1, len(stats)) if stats[i, 4] > 5]
        
        total = len(blobs)
        processed_mask = np.zeros_like(mask_img)
        
        for idx, (label, blob) in enumerate(sorted(blobs, key=lambda item: item[1][4], reverse=True)):
            bx, by, bw, bh, _ = blob
            # Partition large components into tile-sized regions without repeatedly
            # scanning the entire component after each inference.
            for top in range(int(by), int(by + bh), max_tile_size):
                bottom = min(int(by + bh), top + max_tile_size)
                for left in range(int(bx), int(bx + bw), max_tile_size):
                    right = min(int(bx + bw), left + max_tile_size)
                    remaining = (labels[top:bottom, left:right] == label) & (processed_mask[top:bottom, left:right] == 0)
                    if not np.any(remaining):
                        continue
                    cx, cy = (left + right) // 2, (top + bottom) // 2
                    x1 = max(0, cx - max_tile_size // 2)
                    y1 = max(0, cy - max_tile_size // 2)
                    x2 = min(w, x1 + max_tile_size)
                    y2 = min(h, y1 + max_tile_size)
                    x1 = max(0, x2 - max_tile_size)
                    y1 = max(0, y2 - max_tile_size)
                    tile_img = output[y1:y2, x1:x2].copy()
                    tile_mask = mask_img[y1:y2, x1:x2]
                    apply_mask = (tile_mask > 127) & (processed_mask[y1:y2, x1:x2] == 0)
                    res = ImageProcessor._clean_tile(engine, tile_img, tile_mask)
                    history.append((x1, y1, output[y1:y2, x1:x2].copy()))
                    tile_output = output[y1:y2, x1:x2]
                    tile_output[:, :, :3][apply_mask] = res[apply_mask]
                    if tile_output.shape[2] == 4:
                        tile_output[:, :, 3][apply_mask] = 255
                    processed_mask[y1:y2, x1:x2][apply_mask] = 255
            if progress_callback:
                progress_callback(int((idx + 1) / total * 100))

        return output, history

    @staticmethod
    def _clean_tile(engine, tile_img, tile_mask):
        """Run inference on one padded tile and return its RGB pixels."""
        th, tw = tile_img.shape[:2]

        tile_img_rgb = tile_img[:, :, :3]

        ph, pw = ((th + 7) // 8 * 8), ((tw + 7) // 8 * 8)
        pad_h, pad_w = ph - th, pw - tw

        inp_img = cv2.copyMakeBorder(tile_img_rgb, 0, pad_h, 0, pad_w, cv2.BORDER_REFLECT)
        inp_img = inp_img.astype(np.float32) / 255.0
        inp_img = np.transpose(inp_img, (2, 0, 1))[np.newaxis, :]

        inp_mask = cv2.copyMakeBorder(tile_mask, 0, pad_h, 0, pad_w, cv2.BORDER_REFLECT)
        inp_mask = (inp_mask > 127).astype(np.float32)[np.newaxis, np.newaxis, :]

        result = engine.run({'image': inp_img, 'mask': inp_mask})[0][0]
        result = np.clip(np.transpose(result, (1, 2, 0)) * 255, 0, 255).astype(np.uint8)
        return result[:th, :tw]
